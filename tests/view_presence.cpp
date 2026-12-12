#include "presence.hpp"

#include <cassert>
#include <vector>

using namespace std::chrono_literals;

int main() {
    ViewPresence pages;
    const auto start = ViewPresence::Time{};
    const std::string left(32, 'a'), right(32, 'b');
    std::vector<std::string> expired;
    const auto release = [&](const std::string& id) { expired.push_back(id); };
    assert(!pages.needed() && !pages.active(left));
    assert(!pages.update("", 1, true, true, start));
    assert(!pages.update(std::string(32, 'x'), 1, true, true, start));
    assert(!pages.update(left, 0, true, true, start));
    assert(pages.update(left, 1, true, true, start));
    assert(pages.update(right, 1, true, false, start));
    assert(pages.needed() && pages.needed(true));
    assert(pages.active(right) && !pages.active(right, true));
    assert(pages.update(left, 3, false, true, start + 1s));
    assert(!pages.update(left, 2, true, true, start + 2s));
    assert(!pages.active(left) && !pages.needed(true) && pages.needed());
    assert(pages.update(right, 2, true, true, start + 2s));
    assert(pages.expire(start + 2999ms, release) == start + 4s);
    assert(pages.expire(start + 4s, release) == start + 5s);
    assert(expired.empty() && pages.active(right, true));
    assert(pages.expire(start + 5s, release) == ViewPresence::Time::max());
    assert(expired.size() == 1 && expired.front() == right && !pages.needed());
    assert(pages.update(left, 4, true, true, start + 6s));
    assert(pages.needed(true));
}
