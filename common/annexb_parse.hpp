#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>
#include <span>

struct NalSpan {
    size_t offset;      // Start of NAL header (after 3- or 4-byte start code)
    size_t size;        // Bytes from start code to next start code/end
    uint8_t nal_type;   // H.264 forbidden_zero_bit/ref_idc/type -> type & 0x1F
};

inline std::vector<NalSpan> scan_annexb_nals(std::span<const uint8_t> buf) {
    std::vector<NalSpan> out;
    auto find_sc = [&](size_t from) -> size_t {
        for (size_t i = from; i + 3 <= buf.size(); ++i) {
            if (buf[i] == 0 && buf[i + 1] == 0) {
                if (buf[i + 2] == 1) return i;
                if (i + 3 < buf.size() && buf[i + 2] == 0 && buf[i + 3] == 1) return i;
            }
        }
        return buf.size();
    };

    size_t pos = find_sc(0);
    while (pos < buf.size()) {
        size_t sc_len = (pos + 3 < buf.size() && buf[pos + 2] == 0) ? 4 : 3;
        size_t nal_start = pos + sc_len;
        if (nal_start >= buf.size()) break;

        size_t next = find_sc(nal_start);
        uint8_t nal_type = buf[nal_start] & 0x1F;
        out.push_back(NalSpan{nal_start, next - pos, nal_type});
        pos = next;
    }
    return out;
}
