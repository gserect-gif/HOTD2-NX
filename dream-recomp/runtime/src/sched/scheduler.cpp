#include "dream/runtime/sched/scheduler.h"

#include <utility>

namespace dream::sched {

int Scheduler::add(std::string name, Callback cb) {
    events_.push_back(Event{std::move(name), std::move(cb), kNever});
    return static_cast<int>(events_.size() - 1);
}

void Scheduler::request(int id, std::uint64_t cycles) {
    const auto index=static_cast<std::size_t>(id);
    auto& e = events_[index];
    e.deadline = cycles == kNever ? kNever : now_ + cycles;
    if(index==next_)refresh_next();
    else if(e.deadline!=kNever&&(next_==NoEvent||e.deadline<events_[next_].deadline||
            (e.deadline==events_[next_].deadline&&index<next_)))next_=index;
}

std::uint64_t Scheduler::next_deadline() const noexcept {
    return next_==NoEvent?kNever:events_[next_].deadline;
}

void Scheduler::refresh_next() noexcept {
    next_=NoEvent;
    for(std::size_t i=0;i<events_.size();++i){
        if(events_[i].deadline!=kNever&&(next_==NoEvent||events_[i].deadline<events_[next_].deadline))next_=i;
    }
}

void Scheduler::advance_to(std::uint64_t target) {
    for (;;) {
        const auto idx=next_;
        if(idx==NoEvent||events_[idx].deadline>target)
            break;
        const auto best=events_[idx].deadline;
        const std::uint64_t late = now_ > best ? now_ - best : 0;
        if (now_ < best)
            now_ = best;
        events_[idx].deadline = kNever;  // the callback may re-arm
        refresh_next();
        events_[idx].cb(now_, late);
    }
    if (target > now_)
        now_ = target;
}

}  // namespace dream::sched
