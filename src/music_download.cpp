#include "music_download.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <list>
#include <mutex>
#include <thread>

namespace foo_quark {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto block = AudioCache::block_bytes;
constexpr auto mib = AudioCache::mib;

bool same_source(const library::Source& a, const library::Source& b) {
    return a.path.account == b.path.account && a.path.fid == b.path.fid &&
        a.size == b.size && a.modified == b.modified;
}

unsigned maximum(NetworkMode mode) { return mode == NetworkMode::high ? 12 : 6; }

struct SourceSession {
    library::Source source;
    std::unique_ptr<quark::Reader> reader;
    bool failed = false;
    bool version_changed = false;
};

struct Job {
    std::shared_ptr<SourceSession> session;
    std::uint64_t first{}, end{}, cursor{};
    unsigned waiters{};
    bool speculative{}, rolling{}, started{}, finished{}, rescued{}, abandon{};
    std::atomic_bool interrupt{false};
    Clock::time_point progress{};
    std::exception_ptr error;
};

} // namespace

struct MusicDownload::Impl {
    Impl(quark::Client& c, AudioCache& a) : client(c), cache(a) {}

    quark::Client& client;
    AudioCache& cache;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool stopping{false};
    NetworkMode mode = NetworkMode::original;
    NetworkStats counters;
    library::Source last_source;
    std::uint64_t position{};
    unsigned successes = 0;
    double body_bytes_per_second = 0;
    Clock::time_point last_rescue{}, backoff{};
    std::vector<std::thread> threads;
    std::list<std::shared_ptr<Job>> jobs;
    std::list<std::shared_ptr<SourceSession>> sources;

    std::shared_ptr<SourceSession> find_session(const library::Source& source, std::string_view generation) {
        const auto it = std::find_if(sources.begin(), sources.end(), [&](const auto& item) {
            return same_source(source, item->source) && item->reader->credential_generation() == generation;
        });
        if (it == sources.end()) return {};
        auto item = *it;
        sources.splice(sources.begin(), sources, it);
        return item;
    }

    std::shared_ptr<SourceSession> session(const library::Source& source, std::string_view generation) {
        {
            const std::lock_guard lock(mutex);
            if (auto existing = find_session(source, generation)) return existing;
        }
        auto reader = client.open({source.path.fid, static_cast<std::uint64_t>(source.size),
            static_cast<std::uint64_t>(source.modified)}, block);
        if (reader->credential_generation() != generation) throw quark::Error(quark::ErrorKind::login);
        const std::lock_guard lock(mutex);
        if (auto existing = find_session(source, generation)) return existing;
        auto item = std::make_shared<SourceSession>(SourceSession{source, std::move(reader)});
        sources.push_front(item);
        if (sources.size() > 8) {
            const auto idle = std::find_if(sources.rbegin(), sources.rend(), [](const auto& candidate) {
                return candidate.use_count() == 1;
            });
            if (idle != sources.rend()) sources.erase(std::prev(idle.base()));
        }
        return item;
    }

    std::shared_ptr<Job> enqueue(const std::shared_ptr<SourceSession>& source, std::uint64_t offset,
        std::uint64_t boundary, bool urgent, bool rolling = false) {
        const auto first = offset - offset % block;
        auto end = boundary;
        for (const auto& job : jobs) {
            if (job->session != source || job->abandon) continue;
            if (job->first <= first && first < job->end) {
                if (urgent) ++job->waiters;
                return job;
            }
            if (job->first > first) end = (std::min)(end, job->first);
        }

        const bool slow = body_bytes_per_second > 0 && body_bytes_per_second < 2.0 * mib;
        const std::uint64_t bulk = (mode == NetworkMode::high && !slow ? 4 : 2) * mib;
        const std::uint64_t length = first < 512 * 1024 ? 512 * 1024 - first :
            urgent ? 512 * 1024 : first < 2 * mib ? 2 * mib - first : bulk;
        auto job = std::make_shared<Job>();
        job->session = source;
        job->first = job->cursor = first;
        job->end = (std::min)(end, first + length);
        job->waiters = urgent ? 1 : 0;
        job->speculative = !urgent;
        job->rolling = rolling;
        jobs.push_back(job);
        changed.notify_all();
        return job;
    }

    void discard(std::shared_ptr<Job> job) {
        job->abandon = true;
        job->interrupt = true;
        if (!job->started) {
            job->finished = true;
            jobs.remove(job);
        }
    }

    std::shared_ptr<Job> choose() {
        if (mode == NetworkMode::original || counters.active >= counters.parallelism) return {};
        for (auto& job : jobs)
            if (!job->started && job->waiters && !job->abandon) return job;
        // Leave one slot for new seeks if a batch already runs at full capacity.
        if (Clock::now() < backoff || counters.active >= counters.parallelism - 1) return {};
        for (auto& job : jobs)
            if (!job->started && !job->abandon) return job;
        return {};
    }

    void worker() {
        std::array<std::byte, block> bytes{};
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock lock(mutex);
                changed.wait_for(lock, 50ms, [&] { return stopping || (job = choose()); });
                if (stopping) return;
                if (!job) continue;
                job->started = true;
                job->progress = Clock::now();
                ++counters.active;
            }
            auto& src = *job->session;
            const auto generation = src.reader->credential_generation();
            auto at = job->first;
            bool rescued = false;
            try {
                std::unique_ptr<quark::Reader> reader;
                std::uint64_t reader_position = UINT64_MAX;
                while (at < job->end) {
                    // Commit the startup body in 64 KiB steps so a decoder need not wait for a full LRU block.
                    const auto quantum = at < 512 * 1024 || rescued ? 64 * 1024 : block;
                    const auto count = static_cast<std::size_t>((std::min)(std::uint64_t(quantum), job->end - at));
                    const auto cancel = [&] { return stopping || job->interrupt.load(); };
                    try {
                        cache.read_blocks(src.source, generation, at, bytes.data(), count,
                            [&](auto start, auto out, auto n) {
                                // Never fetch beyond the interval owned by this job.
                                if (!reader || start != reader_position) {
                                    reader = src.reader->fork((std::min)(job->end - start,
                                        rescued ? std::uint64_t(512 * 1024) : job->end - start));
                                }
                                const bool new_range = start != reader_position;
                                const auto time = Clock::now();
                                const auto got = reader->read_at(start, out, n, cancel);
                                if (!new_range) {
                                    const auto seconds = std::chrono::duration<double>(Clock::now() - time).count();
                                    if (seconds >= 0.001) {
                                        const auto speed = got / seconds;
                                        const std::lock_guard lock(mutex);
                                        body_bytes_per_second = body_bytes_per_second > 0 ?
                                            body_bytes_per_second * 0.85 + speed * 0.15 : speed;
                                    }
                                }
                                reader_position = start + got;
                                return got;
                            }, [&] { src.reader->check_active(cancel); }, true);
                    } catch (const quark::Error& e) {
                        const std::lock_guard lock(mutex);
                        if (e.kind() != quark::ErrorKind::cancelled || !job->rescued || rescued ||
                            stopping || job->abandon) throw;
                        rescued = true;
                        job->interrupt = false;
                        job->progress = Clock::now();
                        reader.reset();
                        continue;
                    }
                    at += count;
                    {
                        const std::lock_guard lock(mutex);
                        job->cursor = at;
                        job->progress = Clock::now();
                        if (rescued) {
                            ++counters.recovered;
                            rescued = false;
                            reader.reset();
                        }
                    }
                    changed.notify_all();
                }
            } catch (...) {
                const std::lock_guard lock(mutex);
                job->error = std::current_exception();
                try {
                    std::rethrow_exception(job->error);
                } catch (const quark::Error& e) {
                    if (e.kind() == quark::ErrorKind::range || e.kind() == quark::ErrorKind::changed) {
                        src.failed = true;
                        if (e.kind() == quark::ErrorKind::changed) {
                            src.version_changed = true;
                            cache.clear();
                        }
                        for (auto it = jobs.begin(); it != jobs.end();) {
                            auto sibling = *it++;
                            if (sibling != job && sibling->session == job->session) discard(sibling);
                        }
                    }
                    if (e.kind() == quark::ErrorKind::rate) {
                        counters.parallelism = 2;
                        successes = 0;
                        backoff = Clock::now() + 3s;
                    }
                } catch (...) {}
            }
            {
                const std::lock_guard lock(mutex);
                --counters.active;
                if (!job->error && !job->rescued && ++successes >= 2 && Clock::now() >= backoff) {
                    successes = 0;
                    if (counters.parallelism < maximum(mode)) ++counters.parallelism;
                }
                job->finished = true;
                jobs.remove(job);
            }
            changed.notify_all();
        }
    }

    void rescue(Job& job, std::unique_lock<std::mutex>& lock) {
        const auto now = Clock::now();
        if (!job.started || job.rescued || job.abandon || now < backoff ||
            now - last_rescue < 2s || now - job.progress < 1600ms) return;
        lock.unlock();
        const auto ranges = cache.resident_ranges(job.session->source, job.session->reader->credential_generation());
        lock.lock();
        if (job.finished || job.abandon || job.rescued || Clock::now() - job.progress < 1600ms) return;
        std::uint64_t ahead = 0;
        for (const auto& [start, end] : ranges)
            if (start >= job.end) ahead += end - start;
        if (ahead < mib && now - job.progress < 3500ms) return;
        job.rescued = true;
        last_rescue = now;
        job.interrupt = true;
        ++counters.rescues;
        if (counters.parallelism > 2) --counters.parallelism;
        successes = 0;
        backoff = now + 650ms;
    }
};

MusicDownload::MusicDownload(quark::Client& client, AudioCache& cache)
    : impl_(std::make_unique<Impl>(client, cache)) {}
MusicDownload::~MusicDownload() { stop(); }

void MusicDownload::set_mode(NetworkMode mode) {
    auto& state = *impl_;
    const std::lock_guard lock(state.mutex);
    if (state.stopping || state.mode == mode) return;
    if (mode != NetworkMode::original) {
        while (state.threads.size() < maximum(mode))
            state.threads.emplace_back([&state] { state.worker(); });
    } else {
        for (auto it = state.jobs.begin(); it != state.jobs.end();) state.discard(*it++);
    }
    state.mode = mode;
    state.counters.parallelism = mode == NetworkMode::original ? 0 : 3;
    state.successes = 0;
    state.body_bytes_per_second = 0;
    state.changed.notify_all();
}

NetworkMode MusicDownload::mode() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->mode;
}

void MusicDownload::stop() {
    auto& state = *impl_;
    {
        const std::lock_guard lock(state.mutex);
        if (state.stopping.exchange(true)) return;
        for (auto it = state.jobs.begin(); it != state.jobs.end();) state.discard(*it++);
    }
    state.changed.notify_all();
    for (auto& thread : state.threads) thread.join();
}

void MusicDownload::cancel_rolling() {
    auto& state = *impl_;
    const std::lock_guard lock(state.mutex);
    for (auto it = state.jobs.begin(); it != state.jobs.end();) {
        auto job = *it++;
        if (job->rolling && !job->waiters) state.discard(job);
    }
    state.changed.notify_all();
}

NetworkStats MusicDownload::stats() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->counters;
}

void MusicDownload::record_read(const library::Source& source, std::uint64_t position, std::size_t delivered,
    std::size_t misses) {
    const std::lock_guard lock(impl_->mutex);
    if (!same_source(impl_->last_source, source)) impl_->last_source = source;
    impl_->position = position;
    impl_->counters.delivered += delivered;
    impl_->counters.cached += delivered - (std::min)(delivered, misses);
}

std::uint64_t MusicDownload::read_position(const library::Source& source) const {
    const std::lock_guard lock(impl_->mutex);
    return same_source(source, impl_->last_source) ? impl_->position : 0;
}
std::size_t MusicDownload::demand(const library::Source& source, quark::Reader& fallback, std::uint64_t offset,
    void* output, std::size_t bytes, const quark::Cancel& cancel) {
    auto& state = *impl_;
    const auto began = Clock::now();
    const auto generation = fallback.credential_generation();
    if (mode() == NetworkMode::original || state.cache.limit_bytes() < mib)
        return fallback.read_at(offset, output, bytes, cancel);
    auto session = state.session(source, generation);
    std::unique_lock lock(state.mutex);
    if (state.stopping) throw quark::Error(quark::ErrorKind::cancelled);
    if (session->version_changed) throw quark::Error(quark::ErrorKind::changed);
    if (session->failed || state.mode == NetworkMode::original) {
        lock.unlock();
        return fallback.read_at(offset, output, bytes, cancel);
    }
    for (auto it = state.jobs.begin(); it != state.jobs.end();) {
        auto pending = *it++;
        if (pending->rolling && !pending->waiters && (pending->session != session ||
            pending->end <= offset || pending->first > offset + 8 * mib)) state.discard(pending);
    }
    auto job = state.enqueue(session, offset, static_cast<std::uint64_t>(source.size), true);
    ++state.counters.head_waits;
    std::size_t copied = 0;
    try {
        for (;;) {
            fallback.check_active(cancel);
            if (state.stopping) throw quark::Error(quark::ErrorKind::cancelled);
            copied = state.cache.copy_resident(source, generation, offset, output, bytes);
            if (copied == bytes || job->finished || session->failed || state.mode == NetworkMode::original) break;
            state.rescue(*job, lock);
            state.changed.wait_for(lock, 25ms);
        }
    } catch (...) {
        if (--job->waiters == 0 && !job->speculative) state.discard(job);
        throw;
    }
    --job->waiters;
    if (session->version_changed) throw quark::Error(quark::ErrorKind::changed);
    state.counters.head_wait_ms += std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();
    if (job->error && !session->failed && state.mode != NetworkMode::original)
        std::rethrow_exception(job->error);
    if (copied == bytes && !session->failed && static_cast<std::uint64_t>(source.size) > state.cache.limit_bytes() &&
        state.jobs.size() < state.counters.parallelism) {
        // Demand is a real file offset. Keep a short rolling window for files too big to pin.
        auto next = job->end;
        const auto cap = (std::min)(next + 4 * mib, static_cast<std::uint64_t>(source.size));
        if (next < cap) state.enqueue(session, next, cap, false, true);
    }
    lock.unlock();
    if (copied == bytes) return copied;
    // A disabled cache, eviction, or validator-less origin still has the original reader.
    return copied + fallback.read_at(offset + copied, static_cast<std::byte*>(output) + copied, bytes - copied, cancel);
}

bool MusicDownload::warm(const library::Source& source, std::uint64_t start, std::uint64_t end,
    const quark::Cancel& cancel) {
    auto& state = *impl_;
    auto witness = state.client.open({source.path.fid, static_cast<std::uint64_t>(source.size),
        static_cast<std::uint64_t>(source.modified)});
    auto session = state.session(source, witness->credential_generation());
    const auto generation = witness->credential_generation();
    std::vector<std::shared_ptr<Job>> batch;
    std::unique_lock lock(state.mutex);
    auto cursor = start;
    while (!state.stopping && state.mode != NetworkMode::original && !session->failed &&
        state.cache.limit_bytes() >= mib &&
        !(cancel && cancel())) {
        std::erase_if(batch, [](const auto& job) { return job->finished; });
        if (cursor >= end && batch.empty()) return true;
        if (cursor < end && batch.size() < state.counters.parallelism) {
            // The cache gives a snapshot of actual contiguous bytes, not completed-task promises.
            const auto ranges = state.cache.resident_ranges(source, generation);
            for (const auto& [a, b] : ranges)
                if (a <= cursor && b > cursor) cursor = b;
            if (cursor < end) {
                auto job = state.enqueue(session, cursor, end, false);
                batch.push_back(job);
                cursor = job->end;
                continue;
            }
        }
        state.changed.wait_for(lock, 35ms);
    }
    for (const auto& job : batch)
        if (!job->finished && !job->waiters) state.discard(job);
    state.changed.notify_all();
    if (session->version_changed) throw quark::Error(quark::ErrorKind::changed);
    return !session->failed;
}

const char* network_mode_name(NetworkMode mode) {
    switch (mode) {
    case NetworkMode::balanced: return "music-balanced";
    case NetworkMode::high: return "music-high";
    default: return "original";
    }
}

} // namespace foo_quark
