#pragma once

#include "../interfaces.hpp"

#include <memory>
#include <string>

namespace novadesk {

class WinMfDecoder : public IVideoDecoder {
public:
    WinMfDecoder();
    ~WinMfDecoder() override;

    WinMfDecoder(const WinMfDecoder&) = delete;
    WinMfDecoder& operator=(const WinMfDecoder&) = delete;

    bool init(VideoCodec codec) override;
    bool decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) override;
    std::string name() const override;
    bool last_decode_needed_more_input() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
