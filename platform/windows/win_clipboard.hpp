#pragma once

#include "../interfaces.hpp"

#include <functional>
#include <memory>
#include <string>

namespace novadesk {

class WinClipboard : public IClipboard {
public:
    WinClipboard();
    ~WinClipboard() override;

    WinClipboard(const WinClipboard&) = delete;
    WinClipboard& operator=(const WinClipboard&) = delete;

    void start(std::function<void(const std::string&)> on_local_change) override;
    void stop() override;
    void set_text(const std::string& text) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
