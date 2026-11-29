#include "../RadioMicHistory.h"

#include <array>
#include <cassert>

int main()
{
    constexpr std::array<int16_t, 6> speech{13, -20, 3000, -50, 70, 80};
    constexpr auto begin = RadioMicHistory::capacity - 2;
    constexpr std::array<int16_t, 8> expected{0, 13, -20, 3000, -50, 70, 80, 0};

    RadioMicHistory history{};
    std::array<int16_t, 8> first{};
    std::array<int16_t, 8> second{};
    history.Write(begin - 10, speech.data(), speech.size());
    history.AddReader();
    history.Read(begin - 10, first.data(), first.size());
    assert((first == std::array<int16_t, 8>{}));
    assert(history.Status(begin).queued_frames == 0);
    assert(history.Status(begin).target_frames == 960);
    history.AddReader();

    history.Write(begin, speech.data(), speech.size());
    assert(history.Status(begin + 2).queued_frames == 4);
    assert(history.Status(begin + 10).queued_frames == -4);
    history.Read(begin - 1, first.data(), first.size());
    history.Read(begin - 1, second.data(), second.size());
    assert(first == expected);
    assert(second == expected);

    constexpr auto afterGap = begin + 9;
    history.Write(afterGap, speech.data(), speech.size());
    history.Read(begin + 4, first.data(), first.size());
    assert((first == std::array<int16_t, 8>{70, 80, 0, 0, 0, 13, -20, 3000}));

    history.Clear();
    assert(history.Status(afterGap).active_capture_streams == 2);
    assert(history.Status(afterGap).queued_frames == 0);
    history.Read(begin - 1, first.data(), first.size());
    assert((first == std::array<int16_t, 8>{}));

    std::array<int16_t, RADIOMIC_MAX_WRITE_FRAMES> large{};
    large.fill(9000);
    const auto now = afterGap + 50;
    history.Write(now, large.data(), large.size());
    history.Write(now, large.data(), large.size());
    assert(history.Status(now).queued_frames == static_cast<int32_t>(RadioMicHistory::maximumLead));
    history.Write(now, speech.data(), speech.size());
    assert(history.Status(now).queued_frames == 6);
    history.Read(now - 1, first.data(), first.size());
    assert(first == expected);

    auto later = now + RadioMicHistory::capacity + 10;
    history.Write(later, speech.data(), speech.size());
    history.Read(now, first.data(), first.size());
    assert((first == std::array<int16_t, 8>{}));
    history.Read(later - 1, first.data(), first.size());
    assert(first == expected);

    history.RemoveReader();
    assert(history.Status(later).active_capture_streams == 1);
    history.RemoveReader();
    history.AddReader();
    history.Read(later - 1, first.data(), first.size());
    assert((first == std::array<int16_t, 8>{}));
}
