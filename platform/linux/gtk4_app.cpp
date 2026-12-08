#include "../../core/discovery.hpp"
#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../../core/session.hpp"
#include "../../core/stun.hpp"
#include "../../core/trust_store.hpp"
#include "../common/opus_codec.hpp"
#include "ffmpeg_encoder.hpp"
#include "linux_backend.hpp"
#include "linux_gamepad_host.hpp"
#include "pulse_audio.hpp"
#include "vulkan_dmabuf.hpp"

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

static const char* kObsidianCoralCss = R"CSS(
window {
    background: linear-gradient(180deg, #0D111A 0%, #090C12 100%);
    color: #F1F5F9;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 13px;
}
.sidebar {
    background-color: #10151F;
    border-right: 1px solid rgba(255, 255, 255, 0.08);
    padding: 18px 14px 14px 14px;
}
.drawer {
    background-color: #10151F;
    border-left: 1px solid rgba(255, 255, 255, 0.08);
    padding: 18px 14px 14px 14px;
}
.brand-badge {
    background-image: linear-gradient(135deg, #F0524D 0%, #F57A5E 100%);
    color: #FFFFFF;
    font-family: "Inter", "JetBrains Mono", sans-serif;
    font-size: 15px;
    font-weight: 800;
    letter-spacing: -0.4px;
    border-radius: 10px;
    min-width: 38px;
    min-height: 38px;
    box-shadow: 0 4px 16px rgba(239, 68, 68, 0.38), inset 0 1px 0 rgba(255, 255, 255, 0.24);
}
.brand-name {
    font-size: 16px;
    font-weight: 700;
    color: #F8FAFC;
    letter-spacing: -0.25px;
}
.brand-ver {
    background-color: rgba(242, 102, 82, 0.16);
    color: #F57B5E;
    border: 1px solid rgba(244, 122, 96, 0.44);
    border-radius: 6px;
    padding: 1px 7px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 800;
}
.brand-sub {
    color: #7D8B9D;
    font-size: 11px;
    font-weight: 500;
}
.footer-cap {
    color: #64748B;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 9.5px;
}
.page-title {
    font-size: 22px;
    font-weight: 700;
    color: #F8FAFC;
    letter-spacing: -0.3px;
}
.drawer-title {
    font-size: 14.5px;
    font-weight: 700;
    color: #F8FAFC;
}
.drawer-hdr-icon {
    color: #94A3B8;
}
.card-title {
    font-size: 14px;
    font-weight: 700;
    color: #F8FAFC;
}
.section-k {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 0.9px;
    color: #7D8B9D;
}
.field-lbl {
    font-size: 12px;
    font-weight: 500;
    color: #94A3B8;
}
.subtitle {
    color: #7D8B9D;
    font-size: 11.5px;
}
.mono-info {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #94A3B8;
}
.card-surface {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 13px;
    padding: 13px 15px;
}
.pin-hero-card {
    background-color: #151B27;
    border: 1px solid rgba(244, 162, 132, 0.48);
    border-radius: 14px;
    padding: 14px 17px;
    box-shadow: 0 0 22px rgba(233, 83, 79, 0.14);
}
.pin-keycap {
    background-color: #1F2736;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    min-width: 36px;
    min-height: 42px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 21px;
    font-weight: 800;
    color: #FFFFFF;
}
.metric-v {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 16px;
    font-weight: 700;
    color: #F8FAFC;
}
.pill-live {
    background-color: #133429;
    border: 1px solid rgba(52, 211, 153, 0.44);
    color: #34D399;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
.pill-idle {
    background-color: #1E2634;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #94A3B8;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
button.nav-btn {
    background-color: transparent;
    background-image: none;
    color: #94A3B8;
    font-size: 13px;
    font-weight: 600;
    border-radius: 10px;
    padding: 9px 11px;
    border: 1px solid transparent;
    box-shadow: none;
}
button.nav-btn:hover {
    background-color: #18202E;
    color: #F8FAFC;
}
button.nav-btn.nav-active {
    background-image: linear-gradient(180deg, rgba(239, 68, 68, 0.18) 0%, rgba(233, 83, 79, 0.09) 100%);
    background-color: rgba(239, 68, 68, 0.12);
    border: 1px solid rgba(244, 122, 96, 0.44);
    color: #FFFFFF;
    box-shadow: 0 4px 16px rgba(233, 83, 79, 0.16), inset 0 -1px 0 rgba(244, 122, 96, 0.36);
}
button.nav-btn.nav-active image {
    color: #F47A60;
}
button.primary-btn {
    background-image: linear-gradient(90deg, #EE524D 0%, #F57B5E 100%);
    color: #FFFFFF;
    font-size: 12px;
    font-weight: 700;
    border-radius: 8px;
    padding: 5px 14px;
    min-height: 30px;
    border: none;
    box-shadow: 0 2px 10px rgba(238, 82, 77, 0.22);
}
button.primary-btn:hover {
    opacity: 0.92;
}
button.top-qc-btn {
    background-image: linear-gradient(90deg, #EE524D 0%, #F57B5E 100%);
    color: #FFFFFF;
    font-size: 12px;
    font-weight: 700;
    border-radius: 8px;
    padding: 0 14px;
    min-height: 32px;
    border: none;
    box-shadow: 0 2px 12px rgba(238, 82, 77, 0.28);
}
button.top-qc-btn:hover {
    opacity: 0.92;
}
button.action-btn {
    background-color: #1F2736;
    background-image: none;
    color: #E2E8F0;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(255, 255, 255, 0.11);
    border-radius: 8px;
    padding: 5px 12px;
    box-shadow: none;
}
button.action-btn:hover {
    background-color: #293347;
    border-color: rgba(255, 255, 255, 0.18);
}
button.action-btn:disabled {
    background-color: #1A212E;
    color: #94A3B8;
    border-color: rgba(255, 255, 255, 0.12);
    opacity: 0.68;
}
button.card-connect-btn {
    background-image: linear-gradient(90deg, #EE524D 0%, #F57B5E 100%);
    color: #FFFFFF;
    font-size: 11.5px;
    font-weight: 700;
    border-radius: 7px;
    padding: 3px 13px;
    min-height: 26px;
    border: none;
    box-shadow: 0 2px 8px rgba(238, 82, 77, 0.22);
}
button.card-connect-btn:hover {
    opacity: 0.92;
}
button.card-files-btn {
    background-color: rgba(233, 83, 79, 0.14);
    background-image: none;
    color: #F4A99B;
    font-size: 11.5px;
    font-weight: 600;
    border: 1px solid rgba(244, 122, 96, 0.34);
    border-radius: 7px;
    padding: 3px 12px;
    min-height: 26px;
    box-shadow: none;
}
button.card-files-btn:hover {
    background-color: rgba(233, 83, 79, 0.24);
    border-color: rgba(244, 122, 96, 0.52);
    color: #FFFFFF;
}
button.card-wake-btn {
    background-color: #202735;
    background-image: none;
    color: #A8B4C4;
    font-size: 11.5px;
    font-weight: 600;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 7px;
    padding: 3px 13px;
    min-height: 26px;
    box-shadow: none;
}
button.card-wake-btn:hover {
    background-color: #2A3446;
    border-color: rgba(255, 255, 255, 0.18);
    color: #F8FAFC;
}
button.icon-btn {
    background-color: transparent;
    background-image: none;
    color: #8A96A8;
    border: none;
    border-radius: 7px;
    padding: 4px;
    min-width: 26px;
    min-height: 26px;
    box-shadow: none;
}
button.icon-btn:hover {
    background-color: #1E2634;
    color: #F8FAFC;
}
button.quit-btn {
    background-color: rgba(233, 83, 79, 0.11);
    background-image: none;
    color: #FCA5A5;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(233, 83, 79, 0.36);
    border-radius: 10px;
    padding: 8px 10px;
    box-shadow: none;
}
button.quit-btn:hover {
    background-color: #E9534F;
    border-color: #E9534F;
    color: #FFFFFF;
}
.quit-confirm {
    background-color: rgba(233, 83, 79, 0.12);
    border: 1px solid rgba(233, 83, 79, 0.38);
    border-radius: 10px;
    padding: 8px 9px;
}
.quit-warn {
    color: #FCA5A5;
    font-size: 11px;
    font-weight: 600;
}
dropdown > button {
    background-color: #1F2736;
    background-image: none;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 10px;
    min-height: 28px;
    font-size: 12px;
    box-shadow: none;
}
dropdown > button:hover {
    background-color: #293347;
    border-color: rgba(255, 255, 255, 0.18);
}
popover > contents {
    background-color: #161E2B;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 10px;
}
popover listview row:selected {
    background-color: #232D3F;
    color: #F8FAFC;
}
entry {
    background-color: #0E131C;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 9px;
    min-height: 28px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
}
entry:focus-within {
    border-color: #F47A60;
}
switch {
    background-color: #202838;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 999px;
    min-width: 40px;
    min-height: 22px;
}
switch:checked {
    background-color: #E9534F;
    border-color: #E9534F;
}
switch.audio-switch:checked {
    background-color: #22C594;
    border-color: #22C594;
}
switch > slider {
    background-color: #FFFFFF;
    border-radius: 999px;
    min-width: 16px;
    min-height: 16px;
    margin: 2px;
}
scale trough {
    background-color: #202838;
    border: none;
    border-radius: 999px;
    min-height: 5px;
}
scale highlight {
    background-image: linear-gradient(90deg, #E9534F 0%, #F47A60 100%);
    border-radius: 999px;
}
scale slider {
    background-color: #FFFFFF;
    border: none;
    border-radius: 999px;
    min-width: 14px;
    min-height: 14px;
    margin: -5px 0;
}
.transfer-row {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
    padding: 9px 11px;
}
.t-name {
    font-size: 12px;
    font-weight: 600;
    color: #F1F5F9;
}
.t-speed {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 10.5px;
    color: #8A96A8;
}
.t-dir-in {
    color: #94A3B8;
}
.t-dir-out {
    color: #34D399;
}
.t-check-badge {
    background-color: #22C57E;
    color: #062114;
    border-radius: 999px;
    min-width: 15px;
    min-height: 15px;
    padding: 1px;
}
.t-ok {
    color: #CBD5E1;
    font-size: 11px;
    font-weight: 500;
}
.t-fail {
    color: #F87171;
    font-size: 11px;
    font-weight: 600;
}
button.t-mini-btn {
    background-color: #1F2736;
    background-image: none;
    color: #CBD5E1;
    font-size: 10.5px;
    font-weight: 600;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 6px;
    padding: 1px 8px;
    min-height: 22px;
    box-shadow: none;
}
button.t-mini-btn:hover {
    background-color: #2A3447;
    color: #FFFFFF;
}
progressbar trough {
    background-color: #1F2937;
    border-radius: 999px;
    min-height: 4px;
}
progressbar progress {
    background-color: #22C57E;
    border-radius: 999px;
    min-height: 4px;
}
button.drop-zone {
    background-color: rgba(233, 83, 79, 0.045);
    background-image: none;
    color: #CBD5E1;
    border: 1.5px dashed rgba(244, 122, 96, 0.54);
    border-radius: 11px;
    min-height: 92px;
    padding: 14px 12px;
    box-shadow: none;
}
button.drop-zone:hover,
button.drop-zone.drop-hover {
    background-color: rgba(244, 122, 96, 0.12);
    border-color: #F47A60;
    color: #FFFFFF;
}
.drop-icon {
    color: #94A3B8;
}
.drop-title {
    font-size: 12px;
    font-weight: 500;
    color: #CBD5E1;
}
.drop-sub {
    font-size: 10px;
    color: #64748B;
}
list {
    background-color: #161E2B;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
}
list > row {
    padding: 9px 12px;
    border-bottom: 1px solid rgba(255, 255, 255, 0.06);
    color: #F1F5F9;
}
list > row:hover {
    background-color: #1E2738;
}
list > row:selected {
    background-color: #253044;
    color: #FFFFFF;
}
separator {
    background-color: rgba(255, 255, 255, 0.08);
}
flowboxchild {
    padding: 0;
    margin: 0;
    background: transparent;
    border: none;
    outline: none;
}
.device-card {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 13px;
    padding: 10px 10px 11px 10px;
}
.device-card:hover {
    border-color: rgba(244, 122, 96, 0.48);
    box-shadow: 0 6px 20px rgba(0, 0, 0, 0.30);
}
.device-preview-wrap {
    background-color: #0B0F17;
    border: 1px solid rgba(255, 255, 255, 0.07);
    border-radius: 10px;
}
.badge-os {
    background-color: rgba(11, 15, 23, 0.86);
    border: 1px solid rgba(255, 255, 255, 0.14);
    color: #F8FAFC;
    border-radius: 7px;
    padding: 3px 9px 3px 6px;
    font-size: 11px;
    font-weight: 700;
}
.badge-lan {
    background-color: #24B874;
    border: 1px solid rgba(255, 255, 255, 0.16);
    color: #051F13;
    border-radius: 7px;
    padding: 3px 9px;
    font-size: 10.5px;
    font-weight: 800;
}
.badge-remote {
    background-color: #28C2EB;
    border: 1px solid rgba(255, 255, 255, 0.18);
    color: #051E2A;
    border-radius: 7px;
    padding: 3px 9px 3px 7px;
    font-size: 10.5px;
    font-weight: 800;
}
.badge-offline {
    background-color: rgba(45, 52, 66, 0.86);
    border: 1px solid rgba(255, 255, 255, 0.14);
    color: #CBD5E1;
    border-radius: 7px;
    padding: 3px 9px;
    font-size: 10.5px;
    font-weight: 700;
}
.filter-group {
    background-color: #131823;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 9px;
    padding: 2px;
}
button.filter-pill {
    background-color: transparent;
    background-image: none;
    color: #94A3B8;
    border: 1px solid transparent;
    border-radius: 7px;
    padding: 2px 10px;
    min-height: 26px;
    font-size: 11.5px;
    font-weight: 600;
    box-shadow: none;
}
button.filter-pill:hover {
    background-color: rgba(255, 255, 255, 0.04);
    color: #F8FAFC;
}
button.filter-pill.active {
    background-color: #263042;
    border-color: rgba(255, 255, 255, 0.10);
    color: #FFFFFF;
}
entry.search-entry {
    background-color: #121722;
    border: 1px solid rgba(255, 255, 255, 0.09);
    border-radius: 8px;
    min-height: 32px;
    padding: 0 9px;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 12px;
}
entry.search-entry > image.left {
    color: #64748B;
    margin-right: 4px;
}
.card-meta-stack {
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 11.5px;
    color: #8A96A8;
}
.card-id-lbl {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #64748B;
}
.rtt-emerald {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11.5px;
    font-weight: 700;
    color: #34D399;
}
.rtt-cyan {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11.5px;
    font-weight: 700;
    color: #38BDF8;
}
.nav-count-badge {
    background-color: #202838;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #E2E8F0;
    border-radius: 6px;
    padding: 1px 6px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 700;
}
.local-node-card {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 11px;
    padding: 9px 11px;
}
.remote-id-card {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 11px;
    padding: 10px 12px;
}
.remote-id-val {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 13.5px;
    font-weight: 800;
    color: #F8FAFC;
    letter-spacing: 0.4px;
}
.bottom-bar {
    background-color: #0B0E16;
    border-top: 1px solid rgba(255, 255, 255, 0.08);
    padding: 5px 16px;
    min-height: 30px;
}
.bottom-bar-lbl {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #8A96A8;
}
.bottom-bar-lbl.bottom-bar-ok {
    color: #34D399;
}
.status-dot-live {
    background-color: #34D399;
    border-radius: 999px;
    min-width: 8px;
    min-height: 8px;
    box-shadow: 0 0 8px rgba(52, 211, 153, 0.70);
}
.status-dot-idle {
    background-color: #64748B;
    border-radius: 999px;
    min-width: 8px;
    min-height: 8px;
}
.uhid-banner {
    background-color: rgba(245, 158, 11, 0.08);
    background-image: linear-gradient(90deg, rgba(245, 158, 11, 0.09) 0%, rgba(238, 82, 77, 0.07) 100%);
    border: 1px solid rgba(244, 148, 92, 0.42);
    border-radius: 11px;
    padding: 8px 13px;
}
.uhid-banner-ico {
    color: #F59E0B;
}
.uhid-banner-lbl {
    color: #E2E8F0;
    font-size: 12px;
    font-weight: 500;
}
.status-ready {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11.5px;
    font-weight: 600;
    color: #34D399;
}
.status-needed {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11.5px;
    font-weight: 600;
    color: #F59E0B;
}
button.compact-coral-btn {
    background-image: linear-gradient(90deg, #EE524D 0%, #F57B5E 100%);
    color: #FFFFFF;
    font-size: 11.5px;
    font-weight: 700;
    border-radius: 7px;
    padding: 3px 13px;
    min-height: 26px;
    border: none;
    box-shadow: 0 2px 8px rgba(238, 82, 77, 0.24);
}
button.compact-coral-btn:hover {
    opacity: 0.92;
}
button.compact-coral-btn:disabled {
    opacity: 0.58;
}
.nav-section-lbl {
    font-size: 9.5px;
    font-weight: 700;
    letter-spacing: 1.0px;
    color: #64748B;
    padding: 6px 8px 2px 8px;
}
.engine-strip {
    background-color: #131A26;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 11px;
    padding: 9px 13px;
}
.cap-chip-ok {
    background-color: #133429;
    border: 1px solid rgba(52, 211, 153, 0.38);
    color: #34D399;
    border-radius: 999px;
    padding: 2px 8px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 700;
}
.cap-chip-cyan {
    background-color: rgba(56, 189, 248, 0.13);
    border: 1px solid rgba(56, 189, 248, 0.36);
    color: #38BDF8;
    border-radius: 999px;
    padding: 2px 8px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 700;
}
.cap-chip-coral {
    background-color: rgba(242, 102, 82, 0.14);
    border: 1px solid rgba(244, 122, 96, 0.40);
    color: #F57B5E;
    border-radius: 999px;
    padding: 2px 8px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 700;
}
.cap-chip-muted {
    background-color: #1C2331;
    border: 1px solid rgba(255, 255, 255, 0.09);
    color: #94A3B8;
    border-radius: 999px;
    padding: 2px 8px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 600;
}
.metric-well {
    background-color: #10151F;
    border: 1px solid rgba(255, 255, 255, 0.07);
    border-radius: 10px;
    padding: 9px 11px;
}
.preset-bar {
    background-color: #10151F;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
    padding: 3px;
}
button.preset-pill {
    background-color: transparent;
    background-image: none;
    color: #94A3B8;
    border: 1px solid transparent;
    border-radius: 7px;
    padding: 4px 10px;
    min-height: 27px;
    font-size: 11.5px;
    font-weight: 600;
    box-shadow: none;
}
button.preset-pill:hover {
    background-color: #18202E;
    color: #F8FAFC;
}
button.preset-pill.active {
    background-image: linear-gradient(180deg, rgba(242, 102, 82, 0.20) 0%, rgba(238, 82, 77, 0.10) 100%);
    background-color: rgba(242, 102, 82, 0.14);
    border: 1px solid rgba(244, 122, 96, 0.46);
    color: #FFFFFF;
}
.diag-terminal {
    background-color: #0B0F17;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
    padding: 11px 13px;
}
.topo-card {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 12px;
    padding: 11px 13px;
}
button.node-card-btn {
    background-color: transparent;
    background-image: none;
    border: none;
    padding: 0;
    margin: 0;
    box-shadow: none;
}
button.node-card-btn:hover .local-node-card {
    border-color: rgba(244, 122, 96, 0.44);
    background-color: #192130;
}
expander > title {
    color: #94A3B8;
    font-size: 12px;
    font-weight: 600;
    padding: 4px 2px;
}
.top-utility-bar {
    background-color: #10151F;
    border-bottom: 1px solid rgba(255, 255, 255, 0.08);
    padding: 8px 16px;
    min-height: 52px;
}
button.top-nav-btn {
    background-color: #18202E;
    background-image: none;
    color: #CBD5E1;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(255, 255, 255, 0.09);
    border-radius: 8px;
    padding: 5px 12px;
    min-height: 30px;
    box-shadow: none;
}
button.top-nav-btn:hover {
    background-color: #232D40;
    color: #FFFFFF;
}
button.top-nav-btn.nav-active {
    background-image: linear-gradient(180deg, rgba(242, 102, 82, 0.22) 0%, rgba(238, 82, 77, 0.11) 100%);
    background-color: rgba(242, 102, 82, 0.14);
    border: 1px solid rgba(244, 122, 96, 0.48);
    color: #FFFFFF;
}
button.top-quit-btn {
    background-color: rgba(233, 83, 79, 0.10);
    background-image: none;
    color: #FCA5A5;
    border: 1px solid rgba(233, 83, 79, 0.30);
    border-radius: 8px;
    min-width: 32px;
    min-height: 30px;
    padding: 4px;
    box-shadow: none;
}
button.top-quit-btn:hover {
    background-color: #EE524D;
    border-color: #EE524D;
    color: #FFFFFF;
}
.host-split-pane {
    background-color: #10151F;
    border-right: 1px solid rgba(255, 255, 255, 0.08);
    padding: 12px 16px;
}
.remote-split-pane {
    padding: 14px 20px;
}
.hub-section-title {
    font-size: 12.5px;
    font-weight: 800;
    letter-spacing: 0.7px;
    color: #F8FAFC;
}
.hub-section-sub {
    font-size: 12.5px;
    font-weight: 700;
    letter-spacing: 0.5px;
    color: #94A3B8;
}
.hub-pin-card {
    padding: 10px 12px;
}
.hub-pin-keycap {
    background-color: #1E2533;
    border: 1px solid rgba(255, 255, 255, 0.11);
    border-radius: 8px;
    min-width: 40px;
    min-height: 38px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 19px;
    font-weight: 800;
    color: #FFFFFF;
}
button.hub-preset-tile {
    background-color: #151C28;
    background-image: none;
    border: 1px solid rgba(255, 255, 255, 0.09);
    border-radius: 9px;
    padding: 6px 10px;
    min-height: 0;
    box-shadow: none;
}
button.hub-preset-tile:hover {
    background-color: #1C2535;
    border-color: rgba(255, 255, 255, 0.18);
}
button.hub-preset-tile.active {
    background-image: linear-gradient(180deg, rgba(242, 102, 82, 0.20) 0%, rgba(238, 82, 77, 0.10) 100%);
    background-color: rgba(242, 102, 82, 0.14);
    border: 1px solid rgba(244, 122, 96, 0.56);
}
.pipeline-pill {
    background-color: #0D111A;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 8px;
    padding: 6px 10px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10.5px;
    color: #CBD5E1;
}
.quick-bar-card {
    background-color: #131A26;
    border: 1px solid rgba(255, 255, 255, 0.09);
    border-radius: 11px;
    padding: 9px 11px;
}
.pipeline-stage {
    background-color: #151C28;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-stage-coral {
    background-color: rgba(242, 102, 82, 0.08);
    border: 1px solid rgba(244, 122, 96, 0.50);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-stage-ok {
    background-color: rgba(52, 211, 153, 0.07);
    border: 1px solid rgba(52, 211, 153, 0.42);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-arrow {
    color: #38BDF8;
    font-size: 15px;
    font-weight: 800;
}
.badge-lan-inline {
    background-color: #133429;
    border: 1px solid rgba(52, 211, 153, 0.42);
    color: #34D399;
    border-radius: 999px;
    padding: 2px 9px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 10.5px;
    font-weight: 700;
}
.badge-remote-inline {
    background-color: rgba(56, 189, 248, 0.15);
    border: 1px solid rgba(56, 189, 248, 0.40);
    color: #38BDF8;
    border-radius: 999px;
    padding: 2px 9px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 10.5px;
    font-weight: 700;
}
.badge-offline-inline {
    background-color: #1E2533;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #94A3B8;
    border-radius: 999px;
    padding: 2px 9px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10.5px;
    font-weight: 600;
}
)CSS";

struct DeviceSparkState {
    std::string card_key;
    std::vector<double> samples;
    bool is_remote = false;
    GtkWidget* da = nullptr;
    GtkWidget* rtt_label = nullptr;
};

struct DeviceCardModel {
    std::string key;
    std::string host_id;
    std::string display_id;
    std::string hostname;
    std::string os_name;
    std::string ip;
    uint16_t port = novadesk::kControlPort;
    std::string encoder;
    uint16_t width = 0;
    uint16_t height = 0;
    std::string mac_address;
    std::string route_mode = "lan";
    bool online = false;
    bool paired = false;
    double rtt_ms = 0.0;
    std::vector<double> rtt_history;
    std::string thumb_path;
};

struct TransferRecord {
    uint32_t transfer_id = 0;
    std::string filename;
    std::string full_path;
    bool incoming = true;
    uint64_t bytes_done = 0;
    uint64_t total_bytes = 0;
    bool completed = false;
    bool failed = false;
    double speed_mbps = 0.0;
    std::chrono::steady_clock::time_point last_ts{};
    uint64_t last_bytes = 0;
};

struct PreviewImageState {
    cairo_surface_t* surface = nullptr;
    double alpha = 1.0;
    bool online = true;
    ~PreviewImageState() {
        if (surface) cairo_surface_destroy(surface);
    }
};

struct AppState {
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    std::unique_ptr<novadesk::HostEngine> host;
    novadesk::LinuxGamepadHost* gamepad_host = nullptr; // non-owning; owned by host
    std::atomic<bool> input_setup_running{false};
    bool last_gamepad_perms_ready = false;
    novadesk::DiscoveryScanner scanner;
    std::vector<novadesk::RemoteDisplayInfo> displays;

    std::mutex disc_mu;
    std::vector<novadesk::DiscoveredHost> discovered;
    bool disc_dirty = false;
    std::string exe_dir;
    std::string local_host_id;
    uint16_t active_host_port = novadesk::kControlPort;

    GtkApplication* app = nullptr;
    GtkWindow* main_window = nullptr;
    bool allow_quit = false;
    guint quit_confirm_timer = 0;
    guint copy_reset_timer = 0;
    bool sync_switch_guard = false;

    GtkWidget* stack = nullptr;
    GtkWidget* nav_hub_btn = nullptr;
    GtkWidget* nav_devices_btn = nullptr;
    GtkWidget* nav_devices_badge = nullptr;
    GtkWidget* nav_host_btn = nullptr;
    GtkWidget* nav_host_dot = nullptr;
    GtkWidget* nav_relay_btn = nullptr;
    GtkWidget* nav_transfers_btn = nullptr;
    GtkWidget* nav_transfers_badge = nullptr;
    GtkWidget* nav_settings_btn = nullptr;
    GtkWidget* file_drawer = nullptr;

    // Split Hub widgets
    GtkWidget* host_hub_switch = nullptr;
    GtkWidget* hub_host_pill = nullptr;
    GtkWidget* hub_rid_copy_btn = nullptr;
    std::array<GtkWidget*, 6> hub_pin_digits{};
    GtkWidget* hub_spark_da = nullptr;
    GtkWidget* hub_telemetry_lbl = nullptr;
    GtkWidget* hub_apply_btn = nullptr;
    std::array<GtkWidget*, 4> hub_preset_btns{};
    GtkWidget* hub_peers_pill = nullptr;
    GtkWidget* host_pipe_enc_lbl = nullptr;
    GtkWidget* host_pipe_zc_lbl = nullptr;

    GtkWidget* devices_host_pill = nullptr;
    GtkWidget* local_node_dot = nullptr;
    GtkWidget* local_node_title = nullptr;
    GtkWidget* local_node_sub = nullptr;
    GtkWidget* bottom_bar_dot = nullptr;
    GtkWidget* bottom_bar_label = nullptr;
    GtkWidget* bottom_bar_right_label = nullptr;
    std::string bottom_bar_flash_msg;
    std::chrono::steady_clock::time_point bottom_bar_flash_until{};

    GtkWidget* quit_btn = nullptr;
    GtkWidget* quit_confirm_box = nullptr;

    // Host widgets
    GtkWidget* host_switch = nullptr;
    GtkWidget* host_header_switch = nullptr;
    GtkWidget* host_apply_btn = nullptr;
    bool host_config_dirty = false;
    GtkWidget* host_sub_label = nullptr;
    GtkWidget* host_status_label = nullptr;
    GtkWidget* ip_label = nullptr;
    std::array<GtkWidget*, 6> pin_digits{};
    std::string current_pin;
    GtkWidget* trusted_label = nullptr;
    GtkWidget* conn_client_sub = nullptr;
    GtkWidget* disconnect_btn = nullptr;

    // Telemetry + sparklines
    GtkWidget* metric_res_val = nullptr;
    GtkWidget* metric_fps_val = nullptr;
    GtkWidget* metric_enc_val = nullptr;
    GtkWidget* metric_bw_val = nullptr;
    GtkWidget* spark_disp = nullptr;
    GtkWidget* spark_enc = nullptr;
    GtkWidget* spark_bw = nullptr;
    std::deque<double> disp_hist;
    std::deque<double> enc_hist;
    std::deque<double> bw_hist;

    // Display + Stream controls
    GtkWidget* host_disp_dd = nullptr;
    GtkWidget* host_vdisp_mode_dd = nullptr;
    GtkWidget* host_res_dd = nullptr;
    GtkWidget* host_custom_res_box = nullptr;
    GtkWidget* host_custom_w_entry = nullptr;
    GtkWidget* host_custom_h_entry = nullptr;
    std::array<GtkWidget*, 5> host_preset_btns{};
    int host_preset_idx = 0;
    GtkWidget* host_backend_dd = nullptr;
    GtkWidget* host_codec_dd = nullptr;
    GtkWidget* host_fps_dd = nullptr;
    GtkWidget* host_bitrate_label = nullptr;
    GtkWidget* host_bitrate_scale = nullptr;
    GtkWidget* host_chroma_dd = nullptr;
    GtkWidget* host_hdr_switch = nullptr;
    GtkWidget* host_rc_dd = nullptr;
    GtkWidget* host_abr_switch = nullptr;
    GtkWidget* host_fec_dd = nullptr;
    GtkWidget* host_audio_switch = nullptr;
    GtkWidget* host_mute_speakers_switch = nullptr;
    GtkWidget* host_intra_refresh_switch = nullptr;
    GtkWidget* host_audio_bitrate_dd = nullptr;
    GtkWidget* host_tcp_port_entry = nullptr;
    GtkWidget* host_udp_port_entry = nullptr;
    GtkWidget* host_hw_probe_label = nullptr;
    GtkWidget* host_gamepad_status_pill = nullptr;
    bool updating_host_preset = false;

    // Settings summary, Unattended Service, Diagnostics & Client Permissions controls
    GtkWidget* settings_vdisp_label = nullptr;
    GtkWidget* settings_vk_label = nullptr;
    GtkWidget* settings_trusted_label = nullptr;
    GtkWidget* settings_trusted_list_box = nullptr;
    std::string last_trusted_sig;
    GtkWidget* settings_unattended_sw = nullptr;
    GtkWidget* settings_unattended_label = nullptr;
    bool updating_unattended = false;
    GtkWidget* diag_report_label = nullptr;
    GtkWidget* diag_copy_btn = nullptr;
    std::string cached_diag_report;
    GtkWidget* perm_input_sw = nullptr;
    GtkWidget* perm_clip_sw = nullptr;
    GtkWidget* perm_files_sw = nullptr;
    GtkWidget* perm_audio_sw = nullptr;
    GtkWidget* perm_mic_sw = nullptr;
    GtkWidget* perm_gp_sw = nullptr;
    uint32_t default_permissions = novadesk::kPermAll;
    bool updating_perms = false;
    bool vk_available = false;
    bool vk_enc_h264 = false;
    bool vk_enc_hevc = false;
    bool vk_enc_av1 = false;
    bool vk_dmabuf = false;
    bool opus_compiled = false;
    std::string vk_gpu_name;
    std::string vk_hw_summary;

    // Native Gamepad & DualSense (/dev/uhid + /dev/uinput) widgets
    GtkWidget* host_uhid_banner = nullptr;
    GtkWidget* host_uhid_banner_label = nullptr;
    GtkWidget* host_uhid_enable_btn = nullptr;
    GtkWidget* settings_uhid_label = nullptr;
    GtkWidget* settings_uhid_enable_btn = nullptr;
    std::string uhid_status_override;

    // Client / Devices widgets
    int device_filter = 0; // 0=All, 1=Online, 2=LAN, 3=Remote
    std::string device_search;
    std::array<GtkWidget*, 4> filter_btns{};
    GtkWidget* search_entry = nullptr;
    GtkWidget* quick_connect_box = nullptr;
    GtkWidget* devices_flowbox = nullptr;
    std::string last_cards_sig;
    std::vector<std::unique_ptr<DeviceSparkState>> card_spark_states;
    std::string local_remote_id_str;

    GtkWidget* client_ip_entry = nullptr;
    GtkWidget* client_port_entry = nullptr;
    GtkWidget* client_pin_entry = nullptr;
    std::array<GtkWidget*, 5> client_preset_btns{};
    int client_preset_idx = 0;
    GtkWidget* client_codec_dd = nullptr;
    GtkWidget* client_decoder_dd = nullptr;
    GtkWidget* client_fps_dd = nullptr;
    GtkWidget* client_bitrate_label = nullptr;
    GtkWidget* client_bitrate_scale = nullptr;
    GtkWidget* client_audio_switch = nullptr;
    GtkWidget* client_444_sw = nullptr;
    GtkWidget* client_hdr_sw = nullptr;
    GtkWidget* client_mic_sw = nullptr;
    GtkWidget* client_ptt_sw = nullptr;
    GtkWidget* client_mute_host_sw = nullptr;
    GtkWidget* client_pacing_dd = nullptr;
    GtkWidget* client_mouse_sens_label = nullptr;
    GtkWidget* client_mouse_sens_scale = nullptr;
    bool updating_client_preset = false;
    GtkWidget* client_status_label = nullptr;

    GtkWidget* relay_status_label = nullptr;
    GtkWidget* relay_transport_label = nullptr;
    GtkWidget* relay_lan_val = nullptr;
    GtkWidget* relay_nat_val = nullptr;
    GtkWidget* relay_wan_val = nullptr;
    GtkWidget* relay_target_rid_entry = nullptr;
    GtkWidget* relay_target_pin_entry = nullptr;
    GtkWidget* relay_server_entry = nullptr;
    GtkWidget* relay_token_entry = nullptr;
    GtkWidget* relay_stun_btn = nullptr;
    GtkWidget* relay_rid_copy_btn = nullptr;
    GtkWidget* drawer_rid_copy_btn = nullptr;

    // File Transfers Drawer
    std::mutex transfers_mu;
    std::vector<TransferRecord> transfers;
    bool transfers_dirty = true;
    GtkWidget* transfers_box = nullptr;
    GtkWidget* drop_btn = nullptr;
    GtkWidget* drawer_hint_label = nullptr;
};

std::string get_self_dir() {
    char buf[4096]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        return std::filesystem::path(std::string(buf, static_cast<size_t>(n))).parent_path().string();
    }
    return ".";
}

void set_pin_display(AppState* st, const std::string& pin) {
    st->current_pin = pin;
    for (size_t i = 0; i < 6; ++i) {
        char ch[2] = {(i < pin.size()) ? pin[i] : ' ', '\0'};
        if (st->pin_digits[i]) {
            gtk_label_set_text(GTK_LABEL(st->pin_digits[i]), ch);
        }
        if (st->hub_pin_digits[i]) {
            gtk_label_set_text(GTK_LABEL(st->hub_pin_digits[i]), ch);
        }
    }
}

void draw_hub_telemetry_wave(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!st || width <= 6 || height <= 6) return;

    bool host_live = (st->host && st->host->is_running());
    bool cli_conn = host_live && st->host->stats().client_connected;

    std::vector<double> pts;
    if (cli_conn && st->bw_hist.size() >= 2) {
        pts.assign(st->bw_hist.begin(), st->bw_hist.end());
    } else if (cli_conn && st->enc_hist.size() >= 2) {
        pts.assign(st->enc_hist.begin(), st->enc_hist.end());
    } else if (host_live) {
        // Calm idle readiness contour
        pts = {0.35, 0.38, 0.36, 0.42, 0.39, 0.45, 0.40, 0.37, 0.41, 0.38, 0.36, 0.35};
    } else {
        cairo_set_line_width(cr, 1.2);
        cairo_set_source_rgba(cr, 0.58, 0.64, 0.72, 0.32);
        cairo_move_to(cr, 2.0, height * 0.65);
        cairo_line_to(cr, width - 2.0, height * 0.65);
        cairo_stroke(cr);
        return;
    }

    double mn = *std::min_element(pts.begin(), pts.end());
    double mx = *std::max_element(pts.begin(), pts.end());
    double span = mx - mn;
    if (span < 0.15) {
        double mid = (mn + mx) * 0.5;
        mn = mid - 0.25;
        mx = mid + 0.25;
        span = 0.5;
    }

    size_t n = pts.size();
    std::vector<std::pair<double, double>> coords;
    coords.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        double x = (static_cast<double>(i) / static_cast<double>(n - 1)) * (width - 4) + 2.0;
        double norm = (pts[i] - mn) / span;
        double y = (height - 4.0) - norm * (height - 10.0);
        coords.emplace_back(x, y);
    }

    cairo_new_path(cr);
    cairo_move_to(cr, coords.front().first, height - 1.0);
    for (const auto& pt : coords) cairo_line_to(cr, pt.first, pt.second);
    cairo_line_to(cr, coords.back().first, height - 1.0);
    cairo_close_path(cr);

    cairo_pattern_t* fill = cairo_pattern_create_linear(0, 0, 0, height);
    cairo_pattern_add_color_stop_rgba(fill, 0.0, 0.20, 0.83, 0.60, cli_conn ? 0.30 : 0.18);
    cairo_pattern_add_color_stop_rgba(fill, 1.0, 0.20, 0.83, 0.60, 0.0);
    cairo_set_source(cr, fill);
    cairo_fill(cr);
    cairo_pattern_destroy(fill);

    cairo_set_line_width(cr, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_source_rgba(cr, 0.20, 0.83, 0.60, cli_conn ? 0.96 : 0.72);
    for (size_t i = 0; i < n; ++i) {
        if (i == 0) cairo_move_to(cr, coords[i].first, coords[i].second);
        else cairo_line_to(cr, coords[i].first, coords[i].second);
    }
    cairo_stroke(cr);
}

void push_spark_sample(std::deque<double>& dq, double v) {
    dq.push_back(v);
    while (dq.size() > 24) dq.pop_front();
}

void draw_sparkline(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data) {
    auto* dq = static_cast<std::deque<double>*>(user_data);
    if (!dq || dq->size() < 2 || width <= 4 || height <= 4) return;

    double mn = *std::min_element(dq->begin(), dq->end());
    double mx = *std::max_element(dq->begin(), dq->end());
    double span = std::max(0.001, mx - mn);

    cairo_set_line_width(cr, 1.3);
    cairo_set_source_rgba(cr, 0.54, 0.59, 0.66, 0.72);
    size_t n = dq->size();
    for (size_t i = 0; i < n; ++i) {
        double x = (static_cast<double>(i) / static_cast<double>(n - 1)) * (width - 2) + 1.0;
        double norm = (span <= 0.002) ? 0.5 : (((*dq)[i] - mn) / span);
        double y = (height - 2) - norm * (height - 4);
        if (i == 0) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
    }
    cairo_stroke(cr);
}

void draw_device_sparkline(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data) {
    auto* ss = static_cast<DeviceSparkState*>(user_data);
    if (!ss || ss->samples.empty() || width <= 4 || height <= 4) return;

    std::vector<double> pts = ss->samples;
    if (pts.size() < 6) {
        double base = pts.back();
        static constexpr double kPulse[8] = {0.0, 0.25, -0.35, 0.72, -0.45, 0.55, -0.18, 0.12};
        std::vector<double> synth;
        synth.reserve(8);
        double amp = std::max(0.35, base * 0.08);
        for (size_t i = 0; i < 8; ++i) {
            if (i + pts.size() >= 8) {
                synth.push_back(pts[i + pts.size() - 8]);
            } else {
                synth.push_back(std::max(0.1, base + kPulse[i] * amp));
            }
        }
        pts = std::move(synth);
    }

    double mn = *std::min_element(pts.begin(), pts.end());
    double mx = *std::max_element(pts.begin(), pts.end());
    double span = mx - mn;
    if (span < 0.25) {
        double mid = (mn + mx) * 0.5;
        mn = mid - 0.5;
        mx = mid + 0.5;
        span = 1.0;
    }

    double r = ss->is_remote ? 0.22 : 0.20;
    double g = ss->is_remote ? 0.74 : 0.83;
    double b = ss->is_remote ? 0.97 : 0.60;

    size_t n = pts.size();
    std::vector<std::pair<double, double>> coords;
    coords.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        double x = (static_cast<double>(i) / static_cast<double>(n - 1)) * (width - 4) + 2.0;
        double norm = (pts[i] - mn) / span;
        double y = (height - 2.5) - norm * (height - 5.0);
        coords.emplace_back(x, y);
    }

    // Subtle vertical gradient fill under sparkline
    cairo_new_path(cr);
    cairo_move_to(cr, coords.front().first, height - 1.0);
    for (const auto& pt : coords) cairo_line_to(cr, pt.first, pt.second);
    cairo_line_to(cr, coords.back().first, height - 1.0);
    cairo_close_path(cr);
    cairo_pattern_t* fill = cairo_pattern_create_linear(0, 0, 0, height);
    cairo_pattern_add_color_stop_rgba(fill, 0.0, r, g, b, 0.22);
    cairo_pattern_add_color_stop_rgba(fill, 1.0, r, g, b, 0.0);
    cairo_set_source(cr, fill);
    cairo_fill(cr);
    cairo_pattern_destroy(fill);

    // Crisp anti-aliased waveform stroke
    cairo_set_line_width(cr, 1.45);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_source_rgba(cr, r, g, b, 0.94);
    for (size_t i = 0; i < n; ++i) {
        if (i == 0) cairo_move_to(cr, coords[i].first, coords[i].second);
        else cairo_line_to(cr, coords[i].first, coords[i].second);
    }
    cairo_stroke(cr);
}

void draw_placeholder_preview(cairo_t* cr, int width, int height, bool online) {
    cairo_pattern_t* pat = cairo_pattern_create_linear(0, 0, width, height);
    if (online) {
        cairo_pattern_add_color_stop_rgb(pat, 0.0, 0.08, 0.11, 0.18);
        cairo_pattern_add_color_stop_rgb(pat, 1.0, 0.05, 0.07, 0.11);
    } else {
        cairo_pattern_add_color_stop_rgb(pat, 0.0, 0.07, 0.09, 0.13);
        cairo_pattern_add_color_stop_rgb(pat, 1.0, 0.04, 0.05, 0.08);
    }
    cairo_set_source(cr, pat);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);

    if (online) {
        double wx = width * 0.18;
        double wy = height * 0.20;
        double ww = width * 0.64;
        double wh = height * 0.62;
        cairo_set_source_rgba(cr, 0.12, 0.16, 0.24, 0.90);
        cairo_rectangle(cr, wx, wy, ww, wh);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.09);
        cairo_set_line_width(cr, 1.0);
        cairo_rectangle(cr, wx + 0.5, wy + 0.5, ww - 1.0, wh - 1.0);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.91, 0.33, 0.31, 0.70);
        cairo_rectangle(cr, wx + 8, wy + 8, ww * 0.28, 3);
        cairo_fill(cr);
    } else {
        double cx = width * 0.5;
        double cy = height * 0.50;
        double r = std::min(width, height) * 0.17;
        cairo_push_group(cr);
        cairo_set_source_rgba(cr, 0.58, 0.64, 0.72, 0.45);
        cairo_arc(cr, cx, cy, r, 0.0, 2.0 * M_PI);
        cairo_fill(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_arc(cr, cx + r * 0.38, cy - r * 0.18, r * 0.84, 0.0, 2.0 * M_PI);
        cairo_fill(cr);
        cairo_pop_group_to_source(cr);
        cairo_paint(cr);
    }
}

void draw_preview_surface(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data) {
    auto* ps = static_cast<PreviewImageState*>(user_data);
    if (width <= 2 || height <= 2) return;
    if (!ps || !ps->surface) {
        draw_placeholder_preview(cr, width, height, ps ? ps->online : true);
        return;
    }
    int sw = cairo_image_surface_get_width(ps->surface);
    int sh = cairo_image_surface_get_height(ps->surface);
    if (sw <= 0 || sh <= 0) {
        draw_placeholder_preview(cr, width, height, ps->online);
        return;
    }
    cairo_set_source_rgb(cr, 0.043, 0.055, 0.085);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    double scale = std::max(static_cast<double>(width) / static_cast<double>(sw),
                            static_cast<double>(height) / static_cast<double>(sh));
    double dx = (static_cast<double>(width) - static_cast<double>(sw) * scale) * 0.5;
    double dy = (static_cast<double>(height) - static_cast<double>(sh) * scale) * 0.5;

    cairo_save(cr);
    cairo_translate(cr, dx, dy);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, ps->surface, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint_with_alpha(cr, ps->alpha);
    cairo_restore(cr);
}

cairo_surface_t* load_cairo_surface_from_file(const std::string& path) {
    if (path.empty()) return nullptr;
    GError* err = nullptr;
    GFile* gf = g_file_new_for_path(path.c_str());
    GdkTexture* tex = gdk_texture_new_from_file(gf, &err);
    g_object_unref(gf);
    if (err) g_error_free(err);
    if (!tex) return nullptr;

    int w = gdk_texture_get_width(tex);
    int h = gdk_texture_get_height(tex);
    if (w <= 0 || h <= 0) {
        g_object_unref(tex);
        return nullptr;
    }
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        g_object_unref(tex);
        return nullptr;
    }
    cairo_surface_flush(surf);
    gdk_texture_download(tex, cairo_image_surface_get_data(surf),
                         static_cast<gsize>(cairo_image_surface_get_stride(surf)));
    cairo_surface_mark_dirty(surf);
    g_object_unref(tex);
    return surf;
}

std::string resolve_device_asset_path(const std::string& exe_dir, const std::string& filename) {
    const char* home = std::getenv("HOME");
    std::vector<std::string> candidates = {
        (std::filesystem::path(exe_dir) / "assets" / "devices" / filename).string(),
        (std::filesystem::path(exe_dir) / ".." / "assets" / "devices" / filename).string(),
        (std::filesystem::path(exe_dir) / ".." / "share" / "ragudesk" / "devices" / filename).string(),
        "/usr/share/ragudesk/devices/" + filename,
        "assets/devices/" + filename,
    };
    if (home && *home) {
        candidates.push_back(std::string(home) + "/.local/share/ragudesk/devices/" + filename);
    }
    std::error_code ec;
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec)) return c;
    }
    return {};
}

void open_path_in_desktop(const std::string& path) {
    std::string target = path.empty() ? novadesk::default_downloads_dir() : path;
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec)) {
        target = std::filesystem::path(target).parent_path().string();
    }
    const char* argv[] = {"xdg-open", target.c_str(), nullptr};
    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        if (err) g_error_free(err);
    }
}

void seed_recent_downloads(AppState* st) {
    std::string dl = novadesk::default_downloads_dir();
    std::error_code ec;
    if (!std::filesystem::is_directory(dl, ec)) return;

    struct Item {
        std::string name;
        std::string full;
        uint64_t size;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Item> items;
    for (const auto& entry : std::filesystem::directory_iterator(dl, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string nm = entry.path().filename().string();
        if (nm.empty() || nm[0] == '.') continue;
        uint64_t sz = entry.file_size(ec);
        auto mt = entry.last_write_time(ec);
        items.push_back(Item{nm, entry.path().string(), sz, mt});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.mtime > b.mtime;
    });

    std::lock_guard<std::mutex> lk(st->transfers_mu);
    size_t limit = std::min<size_t>(items.size(), 3);
    for (size_t i = 0; i < limit; ++i) {
        TransferRecord tr;
        tr.transfer_id = static_cast<uint32_t>(i + 1);
        tr.filename = items[i].name;
        tr.full_path = items[i].full;
        tr.incoming = true;
        tr.bytes_done = items[i].size;
        tr.total_bytes = items[i].size;
        tr.completed = true;
        st->transfers.push_back(std::move(tr));
    }
    st->transfers_dirty = true;
}

void handle_file_transfer_event(AppState* st, const novadesk::FileTransferEvent& ev) {
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(st->transfers_mu);
    for (auto& r : st->transfers) {
        if (r.transfer_id == ev.transfer_id && r.incoming == ev.incoming && !r.completed && !r.failed) {
            if (!ev.filename.empty()) r.filename = ev.filename;
            if (!ev.full_path.empty()) r.full_path = ev.full_path;
            r.bytes_done = ev.bytes_done;
            if (ev.total_bytes > 0) r.total_bytes = ev.total_bytes;
            r.completed = ev.completed;
            r.failed = ev.failed;
            double dt = std::chrono::duration<double>(now - r.last_ts).count();
            if (dt >= 0.2 && ev.bytes_done >= r.last_bytes) {
                r.speed_mbps = (static_cast<double>(ev.bytes_done - r.last_bytes) / (1024.0 * 1024.0)) / dt;
                r.last_ts = now;
                r.last_bytes = ev.bytes_done;
            }
            st->transfers_dirty = true;
            return;
        }
    }
    TransferRecord nr;
    nr.transfer_id = ev.transfer_id;
    nr.filename = ev.filename.empty() ? "file" : ev.filename;
    nr.full_path = ev.full_path;
    nr.incoming = ev.incoming;
    nr.bytes_done = ev.bytes_done;
    nr.total_bytes = ev.total_bytes;
    nr.completed = ev.completed;
    nr.failed = ev.failed;
    nr.last_ts = now;
    nr.last_bytes = ev.bytes_done;
    st->transfers.insert(st->transfers.begin(), std::move(nr));
    if (st->transfers.size() > 12) st->transfers.resize(12);
    st->transfers_dirty = true;
}

void spawn_client_process(AppState* st, const std::string& ip, const std::string& port,
                          const std::string& pin) {
    if (ip.empty()) {
        if (st->client_status_label) {
            gtk_label_set_text(GTK_LABEL(st->client_status_label), "Enter target IP and 6-digit PIN.");
        }
        return;
    }
    novadesk::SavedDevice saved;
    bool has_saved = novadesk::find_saved_device(ip, saved);
    if (pin.empty() && !has_saved) {
        if (st->quick_connect_box) gtk_widget_set_visible(st->quick_connect_box, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(st->client_ip_entry), ip.c_str());
        gtk_editable_set_text(GTK_EDITABLE(st->client_port_entry), port.c_str());
        gtk_widget_grab_focus(st->client_pin_entry);
        if (st->client_status_label) {
            gtk_label_set_text(GTK_LABEL(st->client_status_label),
                               "First connection requires 6-digit PIN from remote Host.");
        }
        return;
    }

    std::string client_bin = (std::filesystem::path(st->exe_dir) / "ragudesk-client").string();
    if (!std::filesystem::exists(client_bin)) {
        std::string alt = (std::filesystem::path(st->exe_dir) / "novadesk-client-1.2").string();
        client_bin = std::filesystem::exists(alt) ? alt : "ragudesk-client";
    }

    guint preset_idx = (st->client_preset_idx >= 0 && st->client_preset_idx < 5)
                           ? static_cast<guint>(st->client_preset_idx)
                           : 0;
    guint codec_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_codec_dd));
    guint dec_idx = st->client_decoder_dd
                        ? gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_decoder_dd))
                        : 0;
    guint fps_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_fps_dd));
    int fps_vals[5] = {30, 60, 75, 120, 144};
    int fps = fps_vals[fps_idx < 5 ? fps_idx : 1];
    int mbps = static_cast<int>(gtk_range_get_value(GTK_RANGE(st->client_bitrate_scale)));
    bool audio = gtk_switch_get_active(GTK_SWITCH(st->client_audio_switch));
    bool c444 = st->client_444_sw && gtk_switch_get_active(GTK_SWITCH(st->client_444_sw));
    bool chdr = st->client_hdr_sw && gtk_switch_get_active(GTK_SWITCH(st->client_hdr_sw));
    bool cmic = st->client_mic_sw && gtk_switch_get_active(GTK_SWITCH(st->client_mic_sw));
    bool cptt = st->client_ptt_sw && gtk_switch_get_active(GTK_SWITCH(st->client_ptt_sw));
    bool cmute_host = st->client_mute_host_sw && gtk_switch_get_active(GTK_SWITCH(st->client_mute_host_sw));
    guint pacing_idx = st->client_pacing_dd ? gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_pacing_dd)) : 0;
    double msens = st->client_mouse_sens_scale ? gtk_range_get_value(GTK_RANGE(st->client_mouse_sens_scale)) : 1.0;

    static constexpr const char* kCodecNames[] = {"h264", "hevc", "av1"};
    static constexpr const char* kDecNames[] = {"auto", "vulkan", "vaapi", "nvdec", "sw"};
    static constexpr const char* kPresetCliNames[] = {"custom", "desktop444", "gaming", "hdr", "wan"};
    const char* codec_s = kCodecNames[codec_idx < 3 ? codec_idx : 0];
    const char* dec_s = kDecNames[dec_idx < 5 ? dec_idx : 0];
    const char* preset_s = kPresetCliNames[preset_idx < 5 ? preset_idx : 0];

    std::string rel_spec = st->relay_server_entry
                               ? gtk_editable_get_text(GTK_EDITABLE(st->relay_server_entry))
                               : "";
    std::string rel_tok = st->relay_token_entry
                              ? gtk_editable_get_text(GTK_EDITABLE(st->relay_token_entry))
                              : "";
    std::string rel_host;
    uint16_t rel_port = novadesk::kRelayTcpPort;
    bool has_relay = novadesk::parse_host_port(rel_spec, novadesk::kRelayTcpPort, rel_host, rel_port);
    bool target_is_rid = (ip.rfind("RD-", 0) == 0 || ip.rfind("rd-", 0) == 0);
    if (target_is_rid && !has_relay) {
        const char* warn = "Configure WAN Relay Endpoint in Remote Relay before connecting via Remote ID.";
        if (st->relay_status_label) gtk_label_set_text(GTK_LABEL(st->relay_status_label), warn);
        if (st->client_status_label) gtk_label_set_text(GTK_LABEL(st->client_status_label), warn);
        return;
    }

    std::vector<std::string> args = {client_bin};
    if (target_is_rid && has_relay) {
        args.push_back("--relay");
        args.push_back(rel_host + ":" + std::to_string(rel_port));
        args.push_back("--remote-id");
        args.push_back(ip);
        if (!rel_tok.empty()) {
            args.push_back("--relay-token");
            args.push_back(rel_tok);
        }
    } else {
        args.push_back(ip);
        args.push_back("--port");
        args.push_back(port);
    }
    char sens_buf[24]{};
    std::snprintf(sens_buf, sizeof(sens_buf), "%.2f", std::clamp(msens, 0.25, 3.0));
    args.insert(args.end(), {
        "--fps", std::to_string(fps),
        "--bitrate", std::to_string(mbps),
        "--codec", codec_s,
        "--decoder", dec_s,
        "--audio-codec", novadesk::OpusAudioEncoder::is_compiled() ? "opus" : "adpcm",
        "--fec", (preset_idx == 4) ? "strong" : "auto",
        "--pacing", (pacing_idx == 1) ? "smooth" : "min",
        "--mouse-sens", sens_buf
    });
    if (preset_idx > 0) {
        args.push_back("--preset");
        args.push_back(preset_s);
        if (preset_idx == 2) args.push_back("--intra-refresh");
    }
    args.push_back("--chroma");
    args.push_back(c444 ? "444" : "420");
    if (chdr) args.push_back("--hdr");
    if (cmic) args.push_back("--mic");
    if (cptt) args.push_back("--ptt");
    if (cmute_host) args.push_back("--mute-host");
    if (!pin.empty()) {
        args.push_back("--pin");
        args.push_back(pin);
    }
    if (!audio) args.push_back("--no-audio");

    std::vector<const char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& s : args) argv.push_back(s.c_str());
    argv.push_back(nullptr);

    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv.data()), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        std::string msg = err ? err->message : "Failed to launch ragudesk-client";
        if (err) g_error_free(err);
        if (st->client_status_label) {
            gtk_label_set_text(GTK_LABEL(st->client_status_label), msg.c_str());
        }
    } else {
        std::string msg = "Launched SDL3 viewer -> " + ip + ":" + port;
        if (st->client_status_label) {
            gtk_label_set_text(GTK_LABEL(st->client_status_label), msg.c_str());
        }
    }
}

void resolve_host_override(AppState* st, uint16_t& out_w, uint16_t& out_h) {
    static constexpr uint16_t kPresets[13][2] = {
        {0, 0},
        {1280, 800},
        {1440, 900},
        {1600, 1000},
        {1680, 1050},
        {1920, 1080},
        {1920, 1200},
        {2048, 1280},
        {2560, 1440},
        {2560, 1600},
        {2880, 1800},
        {3440, 1440},
        {3840, 2160},
    };
    out_w = 0;
    out_h = 0;
    if (!st->host_res_dd) return;
    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_res_dd));
    if (idx < 13) {
        out_w = kPresets[idx][0];
        out_h = kPresets[idx][1];
    } else if (st->host_custom_w_entry && st->host_custom_h_entry) {
        int cw = std::atoi(gtk_editable_get_text(GTK_EDITABLE(st->host_custom_w_entry)));
        int ch = std::atoi(gtk_editable_get_text(GTK_EDITABLE(st->host_custom_h_entry)));
        if (cw > 0 && ch > 0) {
            out_w = static_cast<uint16_t>(std::clamp(cw, 1, 65535));
            out_h = static_cast<uint16_t>(std::clamp(ch, 1, 65535));
            novadesk::sanitize_stream_resolution(out_w, out_h);
        }
    }
}

void on_host_res_changed(GObject*, GParamSpec*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!st->host_res_dd) return;
    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_res_dd));
    bool is_custom = (idx == 13);
    if (st->host_custom_res_box) {
        gtk_widget_set_visible(st->host_custom_res_box, is_custom ? TRUE : FALSE);
    }
    if (!is_custom && st->host && st->host->is_running()) {
        uint16_t w = 0, h = 0;
        resolve_host_override(st, w, h);
        st->host->set_resolution_override(w, h);
    }
}

void on_host_custom_apply_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    uint16_t w = 0, h = 0;
    resolve_host_override(st, w, h);
    if (w > 0 && h > 0) {
        gtk_editable_set_text(GTK_EDITABLE(st->host_custom_w_entry), std::to_string(w).c_str());
        gtk_editable_set_text(GTK_EDITABLE(st->host_custom_h_entry), std::to_string(h).c_str());
        if (st->host && st->host->is_running()) {
            st->host->set_resolution_override(w, h);
        }
    }
}

void mark_host_config_dirty(AppState* st) {
    if (!st || st->updating_host_preset || st->sync_switch_guard) return;
    if (!st->host || !st->host->is_running()) return;
    st->host_config_dirty = true;
    if (st->host_apply_btn) gtk_widget_set_visible(st->host_apply_btn, TRUE);
    if (st->hub_apply_btn) gtk_widget_set_visible(st->hub_apply_btn, TRUE);
}

void on_host_dropdown_dirty(GObject*, GParamSpec*, gpointer user_data) {
    mark_host_config_dirty(static_cast<AppState*>(user_data));
}

void on_host_bitrate_changed(GtkRange* range, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    int mbps = static_cast<int>(gtk_range_get_value(range) + 0.5);
    if (st->host_bitrate_label) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Bitrate (%d Mbps)", mbps);
        gtk_label_set_text(GTK_LABEL(st->host_bitrate_label), buf);
    }
    mark_host_config_dirty(st);
}

void on_client_bitrate_changed(GtkRange* range, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    int mbps = static_cast<int>(gtk_range_get_value(range) + 0.5);
    if (st->client_bitrate_label) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Bitrate (%d Mbps)", mbps);
        gtk_label_set_text(GTK_LABEL(st->client_bitrate_label), buf);
    }
}

void on_client_mouse_sens_changed(GtkRange* range, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    double val = gtk_range_get_value(range);
    if (st->client_mouse_sens_label) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Mouse Sens (%.2fx)", val);
        gtk_label_set_text(GTK_LABEL(st->client_mouse_sens_label), buf);
    }
}

void apply_host_preset_index(AppState* st, int idx) {
    if (!st) return;
    if (idx < 0 || idx >= 5) idx = 0;
    st->host_preset_idx = idx;
    for (int i = 0; i < 5; ++i) {
        if (!st->host_preset_btns[i]) continue;
        if (i == idx) gtk_widget_add_css_class(st->host_preset_btns[i], "active");
        else gtk_widget_remove_css_class(st->host_preset_btns[i], "active");
    }
    static constexpr int kHubIdxMap[4] = {2, 1, 3, 4}; // Gaming 120, Desktop 4:4:4, 4K HDR, WAN Saver
    for (int i = 0; i < 4; ++i) {
        if (!st->hub_preset_btns[i]) continue;
        if (kHubIdxMap[i] == idx) gtk_widget_add_css_class(st->hub_preset_btns[i], "active");
        else gtk_widget_remove_css_class(st->hub_preset_btns[i], "active");
    }
    if (idx == 0) {
        mark_host_config_dirty(st);
        return;
    }

    novadesk::StreamPreset preset = novadesk::StreamPreset::CUSTOM;
    if (idx == 1) preset = novadesk::StreamPreset::DESKTOP_444;
    else if (idx == 2) preset = novadesk::StreamPreset::GAMING_ULL;
    else if (idx == 3) preset = novadesk::StreamPreset::CINEMA_4K_HDR;
    else if (idx == 4) preset = novadesk::StreamPreset::WAN_SAVER;

    novadesk::StreamConfig tmp{};
    novadesk::apply_stream_preset(tmp, preset);
    st->updating_host_preset = true;
    if (st->host_codec_dd) {
        guint ci = (tmp.video_codec == novadesk::VideoCodec::AV1) ? 2 :
                   ((tmp.video_codec == novadesk::VideoCodec::HEVC) ? 1 : 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_codec_dd), ci);
    }
    if (st->host_fps_dd) {
        guint fi = (tmp.target_fps >= 144) ? 4 :
                   (tmp.target_fps >= 120) ? 3 :
                   (tmp.target_fps >= 75) ? 2 :
                   (tmp.target_fps >= 60) ? 1 : 0;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_fps_dd), fi);
    }
    if (st->host_bitrate_scale) {
        gtk_range_set_value(GTK_RANGE(st->host_bitrate_scale), std::clamp<double>(tmp.bitrate_kbps / 1000.0, 2.0, 150.0));
    }
    if (st->host_chroma_dd) {
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_chroma_dd), tmp.chroma == novadesk::ChromaFormat::YUV444 ? 1 : 0);
    }
    if (st->host_hdr_switch) {
        gtk_switch_set_active(GTK_SWITCH(st->host_hdr_switch), tmp.color_depth == novadesk::ColorDepth::BIT10_HDR ? TRUE : FALSE);
    }
    if (st->host_intra_refresh_switch) {
        gtk_switch_set_active(GTK_SWITCH(st->host_intra_refresh_switch), tmp.intra_refresh ? TRUE : FALSE);
    }
    if (st->host_rc_dd) {
        guint ri = (tmp.rc_mode == novadesk::RateControlMode::VBR) ? 1 :
                   ((tmp.rc_mode == novadesk::RateControlMode::CQP) ? 2 : 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_rc_dd), ri);
    }
    if (st->host_fec_dd) {
        guint fci = (tmp.fec_mode == novadesk::FecMode::OFF) ? 1 :
                    ((tmp.fec_mode == novadesk::FecMode::STRONG) ? 2 : 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_fec_dd), fci);
    }
    if (st->host_audio_bitrate_dd && tmp.audio_bitrate_kbps > 0) {
        guint abi = (tmp.audio_bitrate_kbps >= 192) ? 3 :
                    (tmp.audio_bitrate_kbps >= 128 ? 2 : (tmp.audio_bitrate_kbps >= 96 ? 1 : 0));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_audio_bitrate_dd), abi);
    }
    if (st->host_abr_switch) {
        gtk_switch_set_active(GTK_SWITCH(st->host_abr_switch), tmp.abr_enabled ? TRUE : FALSE);
    }
    st->updating_host_preset = false;
    mark_host_config_dirty(st);
}

void on_host_preset_pill_clicked(GtkButton* btn, gpointer user_data) {
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "preset-idx"));
    apply_host_preset_index(static_cast<AppState*>(user_data), idx);
}

void on_hub_preset_tile_clicked(GtkButton* btn, gpointer user_data) {
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "preset-idx"));
    apply_host_preset_index(static_cast<AppState*>(user_data), idx);
}

void on_client_preset_pill_clicked(GtkButton* btn, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "preset-idx"));
    if (idx < 0 || idx >= 5) idx = 0;
    st->client_preset_idx = idx;
    for (int i = 0; i < 5; ++i) {
        if (!st->client_preset_btns[i]) continue;
        if (i == idx) gtk_widget_add_css_class(st->client_preset_btns[i], "active");
        else gtk_widget_remove_css_class(st->client_preset_btns[i], "active");
    }
    if (idx == 0) return;

    novadesk::StreamPreset preset = novadesk::StreamPreset::CUSTOM;
    if (idx == 1) preset = novadesk::StreamPreset::DESKTOP_444;
    else if (idx == 2) preset = novadesk::StreamPreset::GAMING_ULL;
    else if (idx == 3) preset = novadesk::StreamPreset::CINEMA_4K_HDR;
    else if (idx == 4) preset = novadesk::StreamPreset::WAN_SAVER;

    novadesk::StreamConfig tmp{};
    novadesk::apply_stream_preset(tmp, preset);
    st->updating_client_preset = true;
    if (st->client_codec_dd) {
        guint ci = (tmp.video_codec == novadesk::VideoCodec::AV1) ? 2 :
                   ((tmp.video_codec == novadesk::VideoCodec::HEVC) ? 1 : 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->client_codec_dd), ci);
    }
    if (st->client_fps_dd) {
        guint fi = (tmp.target_fps >= 144) ? 4 :
                   (tmp.target_fps >= 120) ? 3 :
                   (tmp.target_fps >= 75) ? 2 :
                   (tmp.target_fps >= 60) ? 1 : 0;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(st->client_fps_dd), fi);
    }
    if (st->client_bitrate_scale) {
        gtk_range_set_value(GTK_RANGE(st->client_bitrate_scale), std::clamp<double>(tmp.bitrate_kbps / 1000.0, 2.0, 150.0));
    }
    if (st->client_444_sw) {
        gtk_switch_set_active(GTK_SWITCH(st->client_444_sw), tmp.chroma == novadesk::ChromaFormat::YUV444 ? TRUE : FALSE);
    }
    if (st->client_hdr_sw) {
        gtk_switch_set_active(GTK_SWITCH(st->client_hdr_sw), tmp.color_depth == novadesk::ColorDepth::BIT10_HDR ? TRUE : FALSE);
    }
    st->updating_client_preset = false;
}

uint32_t read_ui_permissions_mask(AppState* st) {
    uint32_t m = 0;
    if (!st->perm_input_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_input_sw))) m |= novadesk::kPermInput;
    if (!st->perm_clip_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_clip_sw))) m |= novadesk::kPermClipboard;
    if (!st->perm_files_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_files_sw))) m |= novadesk::kPermFiles;
    if (!st->perm_audio_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_audio_sw))) m |= novadesk::kPermAudio;
    if (!st->perm_mic_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_mic_sw))) m |= novadesk::kPermMic;
    if (!st->perm_gp_sw || gtk_switch_get_active(GTK_SWITCH(st->perm_gp_sw))) m |= novadesk::kPermGamepad;
    return m;
}

void apply_ui_permissions_mask(AppState* st, uint32_t mask) {
    st->updating_perms = true;
    st->default_permissions = mask;
    if (st->perm_input_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_input_sw), (mask & novadesk::kPermInput) != 0);
    if (st->perm_clip_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_clip_sw), (mask & novadesk::kPermClipboard) != 0);
    if (st->perm_files_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_files_sw), (mask & novadesk::kPermFiles) != 0);
    if (st->perm_audio_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_audio_sw), (mask & novadesk::kPermAudio) != 0);
    if (st->perm_mic_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_mic_sw), (mask & novadesk::kPermMic) != 0);
    if (st->perm_gp_sw) gtk_switch_set_active(GTK_SWITCH(st->perm_gp_sw), (mask & novadesk::kPermGamepad) != 0);
    st->updating_perms = false;
    if (st->host && st->host->is_running()) {
        st->host->set_client_permissions(mask);
    }
}

void on_perm_switch_changed(GObject*, GParamSpec*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->updating_perms) return;
    uint32_t m = read_ui_permissions_mask(st);
    st->default_permissions = m;
    if (st->host && st->host->is_running()) {
        st->host->set_client_permissions(m);
    }
}

void on_perm_full_clicked(GtkButton*, gpointer user_data) {
    apply_ui_permissions_mask(static_cast<AppState*>(user_data), novadesk::kPermAll);
}

void on_perm_guest_clicked(GtkButton*, gpointer user_data) {
    apply_ui_permissions_mask(static_cast<AppState*>(user_data), novadesk::kPermGuestGamepadOnly);
}

static const char* kDefaultUhidBannerText =
    "DualSense Adaptive Triggers & HD Haptics need one-time OS permission";

static const char* kEmbeddedInputSetupScript = R"SH(#!/usr/bin/env bash
set -euo pipefail

export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:${PATH:-}"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root" >&2
    exit 1
fi

install -d -m 0755 /etc/modules-load.d
cat > /etc/modules-load.d/ragudesk.conf <<'EOF'
# Persist kernel modules required for RaguDesk Wayland input, virtual Xbox 360, and native DualSense/DS4
uinput
uhid
EOF
chmod 0644 /etc/modules-load.d/ragudesk.conf

install -d -m 0755 /etc/udev/rules.d
# Remove legacy 85-* rule (ordered after 73-seat-late.rules, which skipped uaccess ACL on /dev/uhid)
rm -f /etc/udev/rules.d/85-ragudesk-uinput.rules
cat > /etc/udev/rules.d/65-ragudesk-input.rules <<'EOF'
# Grant local desktop session users read/write access to /dev/uinput for Wayland gaming input & virtual Xbox 360 gamepads
KERNEL=="uinput", MODE="0660", TAG+="uaccess"
# Grant local desktop session users read/write access to /dev/uhid for virtual DualSense (054c:0ce6) & DualShock 4 (054c:09cc)
KERNEL=="uhid", MODE="0660", TAG+="uaccess"
# Grant direct raw HID access to Sony DualSense / DualSense Edge / DualShock 4 controllers (USB & Bluetooth)
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="0ce6", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="0df2", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="09cc", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="05c4", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:0CE6*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:0DF2*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:09CC*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:05C4*", MODE="0660", TAG+="uaccess"
# Sunshine/inputtino-style explicit libinput classification for virtual USB keyboard & mouse
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Keyboard passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_KEYBOARD}="1"
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Mouse passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_MOUSE}="1"
# Prevent joydev from exposing the fallback RaguDesk Virtual Pointer as a phantom gamepad (/dev/input/js*)
SUBSYSTEM=="input", KERNEL=="js*", ATTRS{name}=="RaguDesk Virtual Pointer", MODE="0000", ENV{ID_INPUT_JOYSTICK}=""
EOF
chmod 0644 /etc/udev/rules.d/65-ragudesk-input.rules

if command -v modprobe >/dev/null 2>&1; then
    modprobe uinput || true
    modprobe uhid || true
fi
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules
    udevadm trigger --action=change --sysname-match=uinput --sysname-match=uhid || true
    udevadm trigger --action=change --subsystem-match=hidraw || true
    udevadm settle --timeout=3 || true
fi

# Fallback for minimal/non-logind systems where uaccess did not grant an ACL to the invoking user
TARGET_UID="${PKEXEC_UID:-${SUDO_UID:-}}"
if [[ "${TARGET_UID}" =~ ^[0-9]+$ ]] && [[ "${TARGET_UID}" != "0" ]] && command -v setfacl >/dev/null 2>&1; then
    for dev in /dev/uhid /dev/uinput; do
        if [[ -e "${dev}" ]]; then
            need_acl=1
            if command -v getfacl >/dev/null 2>&1; then
                acl_out="$(getfacl -p -n "${dev}" 2>/dev/null || true)"
                if grep -Eq "^user:${TARGET_UID}:rw" <<< "${acl_out}"; then
                    need_acl=0
                fi
            fi
            if [[ "${need_acl}" -eq 1 ]]; then
                setfacl -m "u:${TARGET_UID}:rw" "${dev}" || true
            fi
        fi
    done
fi
)SH";

bool has_native_gamepad_permissions() {
    return (::access("/dev/uhid", R_OK | W_OK) == 0) &&
           (::access("/dev/uinput", R_OK | W_OK) == 0);
}

std::string find_bundled_input_setup_script(const std::string& exe_dir) {
    std::vector<std::filesystem::path> candidates = {
        std::filesystem::path(exe_dir) / ".." / "scripts" / "setup_wayland_uinput.sh",
        std::filesystem::path(exe_dir) / ".." / "libexec" / "setup_wayland_uinput.sh",
        std::filesystem::path(exe_dir) / "setup_wayland_uinput.sh",
        "/usr/share/ragudesk/setup_wayland_uinput.sh",
        "/usr/libexec/ragudesk/setup_wayland_uinput.sh",
    };
    const char* home = std::getenv("HOME");
    if (home && *home) {
        candidates.push_back(std::filesystem::path(home) / ".local" / "share" / "ragudesk" /
                             "setup_wayland_uinput.sh");
    }
    std::error_code ec;
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec)) {
            auto canon = std::filesystem::canonical(c, ec);
            return ec ? c.string() : canon.string();
        }
    }
    return {};
}

bool write_temp_input_setup_script(const std::string& path) {
    ::unlink(path.c_str());
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0755);
    if (fd < 0) return false;
    (void)::fchmod(fd, 0755);
    const char* p = kEmbeddedInputSetupScript;
    size_t rem = std::strlen(p);
    while (rem > 0) {
        ssize_t n = ::write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(path.c_str());
            return false;
        }
        p += n;
        rem -= static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
}

void refresh_gamepad_permission_ui(AppState* st) {
    if (!st) return;
    bool ready = has_native_gamepad_permissions();
    bool busy = st->input_setup_running.load();
    st->last_gamepad_perms_ready = ready;

    if (ready) {
        st->uhid_status_override.clear();
    }

    if (st->host_uhid_banner) {
        gtk_widget_set_visible(st->host_uhid_banner, ready ? FALSE : TRUE);
    }
    if (ready && st->host_uhid_banner_label) {
        gtk_label_set_text(GTK_LABEL(st->host_uhid_banner_label), kDefaultUhidBannerText);
    }
    if (st->host_uhid_enable_btn) {
        gtk_widget_set_sensitive(st->host_uhid_enable_btn, busy ? FALSE : TRUE);
        gtk_button_set_label(GTK_BUTTON(st->host_uhid_enable_btn), busy ? "Enabling..." : "Enable");
    }
    if (st->settings_uhid_label) {
        if (ready) {
            gtk_label_set_text(GTK_LABEL(st->settings_uhid_label), "● Ready (DualSense + Xbox)");
            gtk_widget_set_tooltip_text(st->settings_uhid_label, nullptr);
            gtk_widget_remove_css_class(st->settings_uhid_label, "status-needed");
            gtk_widget_add_css_class(st->settings_uhid_label, "status-ready");
        } else {
            const char* lbl = st->uhid_status_override.empty() ? "Setup Needed"
                                                               : st->uhid_status_override.c_str();
            gtk_label_set_text(GTK_LABEL(st->settings_uhid_label), lbl);
            gtk_widget_remove_css_class(st->settings_uhid_label, "status-ready");
            gtk_widget_add_css_class(st->settings_uhid_label, "status-needed");
        }
    }
    if (st->settings_uhid_enable_btn) {
        gtk_widget_set_visible(st->settings_uhid_enable_btn, ready ? FALSE : TRUE);
        gtk_widget_set_sensitive(st->settings_uhid_enable_btn, busy ? FALSE : TRUE);
        gtk_button_set_label(GTK_BUTTON(st->settings_uhid_enable_btn),
                             busy ? "Enabling..." : "Enable DualSense");
    }
    if (st->host_gamepad_status_pill) {
        gtk_label_set_text(GTK_LABEL(st->host_gamepad_status_pill),
                           ready ? "● DualSense Ready" : "Setup Needed");
        gtk_widget_remove_css_class(st->host_gamepad_status_pill, ready ? "cap-chip-muted" : "cap-chip-ok");
        gtk_widget_add_css_class(st->host_gamepad_status_pill, ready ? "cap-chip-ok" : "cap-chip-muted");
    }
}

struct InputSetupIdleCtx {
    AppState* st = nullptr;
    std::shared_ptr<std::atomic<bool>> alive;
    int exit_code = -1;
};

gboolean on_input_setup_finished(gpointer ud) {
    std::unique_ptr<InputSetupIdleCtx> ctx(static_cast<InputSetupIdleCtx*>(ud));
    if (!ctx || !ctx->alive || !ctx->alive->load() || !ctx->st) return G_SOURCE_REMOVE;
    AppState* st = ctx->st;
    const int exit_code = ctx->exit_code;
    st->input_setup_running.store(false);

    const bool uhid_ok = (::access("/dev/uhid", R_OK | W_OK) == 0);
    const bool uinput_ok = (::access("/dev/uinput", R_OK | W_OK) == 0);
    const bool ready = uhid_ok && uinput_ok;

    if (ready) {
        st->uhid_status_override.clear();
        refresh_gamepad_permission_ui(st);
        if (st->gamepad_host) {
            st->gamepad_host->upgrade_fallback_slots();
        }
        st->bottom_bar_flash_msg =
            "● DualSense & Xbox native gamepad enabled (/dev/uhid + /dev/uinput ready)";
        st->bottom_bar_flash_until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        if (st->bottom_bar_label) {
            gtk_label_set_text(GTK_LABEL(st->bottom_bar_label), st->bottom_bar_flash_msg.c_str());
            gtk_widget_add_css_class(st->bottom_bar_label, "bottom-bar-ok");
        }
        std::fprintf(stderr,
                     "[RaguDesk] Native gamepad permissions enabled (/dev/uhid + /dev/uinput ready).\n");
    } else if (exit_code == 126 || exit_code == 127) {
        st->uhid_status_override = "Prompt cancelled";
        refresh_gamepad_permission_ui(st);
        if (st->host_uhid_banner_label) {
            gtk_label_set_text(GTK_LABEL(st->host_uhid_banner_label),
                               "Permission prompt cancelled — click Enable to try again.");
        }
        if (st->settings_uhid_label) {
            gtk_widget_set_tooltip_text(
                st->settings_uhid_label,
                "Permission prompt cancelled — click Enable DualSense to try again.");
        }
    } else if (exit_code == 0) {
        const char* diag = !uhid_ok
            ? "udev applied but /dev/uhid still denied — check logind session/ACL"
            : "udev applied but /dev/uinput still denied — check logind session/ACL";
        st->uhid_status_override = diag;
        refresh_gamepad_permission_ui(st);
        if (st->host_uhid_banner_label) {
            gtk_label_set_text(GTK_LABEL(st->host_uhid_banner_label), diag);
        }
        if (st->settings_uhid_label) {
            gtk_widget_set_tooltip_text(st->settings_uhid_label, diag);
        }
        std::fprintf(stderr, "[RaguDesk] %s (uhid_ok=%d uinput_ok=%d)\n",
                     diag, uhid_ok ? 1 : 0, uinput_ok ? 1 : 0);
    } else {
        std::string diag = (exit_code >= 0)
            ? ("Permission setup failed (exit " + std::to_string(exit_code) +
               ") — run sudo bash scripts/setup_wayland_uinput.sh")
            : "Could not launch Polkit (pkexec) — run sudo bash scripts/setup_wayland_uinput.sh";
        st->uhid_status_override = (exit_code >= 0) ? "Setup Failed — retry" : "pkexec unavailable";
        refresh_gamepad_permission_ui(st);
        if (st->host_uhid_banner_label) {
            gtk_label_set_text(GTK_LABEL(st->host_uhid_banner_label), diag.c_str());
        }
        if (st->settings_uhid_label) {
            gtk_widget_set_tooltip_text(st->settings_uhid_label, diag.c_str());
        }
        std::fprintf(stderr, "[RaguDesk] %s\n", diag.c_str());
    }
    return G_SOURCE_REMOVE;
}

gboolean on_uhid_needed_idle(gpointer ud) {
    std::unique_ptr<InputSetupIdleCtx> ctx(static_cast<InputSetupIdleCtx*>(ud));
    if (!ctx || !ctx->alive || !ctx->alive->load() || !ctx->st) return G_SOURCE_REMOVE;
    AppState* st = ctx->st;
    refresh_gamepad_permission_ui(st);
    if (st->host_uhid_banner && !has_native_gamepad_permissions()) {
        gtk_widget_set_visible(st->host_uhid_banner, TRUE);
    }
    return G_SOURCE_REMOVE;
}

void run_pkexec_input_setup_async(AppState* st) {
    if (!st) return;
    if (st->input_setup_running.exchange(true)) return;
    st->uhid_status_override.clear();
    if (st->host_uhid_banner_label) {
        gtk_label_set_text(GTK_LABEL(st->host_uhid_banner_label), kDefaultUhidBannerText);
    }
    if (st->settings_uhid_label) {
        gtk_widget_set_tooltip_text(st->settings_uhid_label, nullptr);
    }
    refresh_gamepad_permission_ui(st);

    std::string exe_dir = st->exe_dir;
    auto alive = st->alive;

    std::thread([st, exe_dir, alive]() {
        std::string script_path = find_bundled_input_setup_script(exe_dir);
        bool is_temp_script = false;
        if (script_path.empty()) {
            script_path = "/tmp/ragudesk-input-setup-" +
                          std::to_string(static_cast<long>(::getpid())) + ".sh";
            if (write_temp_input_setup_script(script_path)) {
                is_temp_script = true;
            } else {
                script_path.clear();
            }
        }

        int exit_code = -1;
        if (!script_path.empty()) {
            pid_t pid = ::fork();
            if (pid == 0) {
                const char* argv[] = {"pkexec", "/bin/bash", script_path.c_str(), nullptr};
                ::execvp("pkexec", const_cast<char* const*>(argv));
                ::_exit(127);
            } else if (pid > 0) {
                int status = 0;
                pid_t wp = -1;
                while ((wp = ::waitpid(pid, &status, 0)) < 0) {
                    if (errno != EINTR) break;
                }
                if (wp == pid && WIFEXITED(status)) {
                    exit_code = WEXITSTATUS(status);
                }
            }
        }

        if (is_temp_script && !script_path.empty()) {
            ::unlink(script_path.c_str());
        }

        if (exit_code == 0) {
            for (int i = 0; i < 10 && !has_native_gamepad_permissions(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }

        if (alive && alive->load()) {
            auto* ctx = new InputSetupIdleCtx{st, alive, exit_code};
            g_idle_add(on_input_setup_finished, ctx);
        }
    }).detach();
}

void on_enable_dualsense_clicked(GtkButton*, gpointer user_data) {
    run_pkexec_input_setup_async(static_cast<AppState*>(user_data));
}

void set_status_pill(GtkWidget* lbl, const char* text, bool live) {
    if (!lbl) return;
    gtk_label_set_text(GTK_LABEL(lbl), text);
    gtk_widget_remove_css_class(lbl, live ? "pill-idle" : "pill-live");
    gtk_widget_add_css_class(lbl, live ? "pill-live" : "pill-idle");
}

void sync_host_switches(AppState* st, bool active) {
    if (!st) return;
    st->sync_switch_guard = true;
    if (st->host_switch) gtk_switch_set_active(GTK_SWITCH(st->host_switch), active ? TRUE : FALSE);
    if (st->host_header_switch) gtk_switch_set_active(GTK_SWITCH(st->host_header_switch), active ? TRUE : FALSE);
    if (st->host_hub_switch) gtk_switch_set_active(GTK_SWITCH(st->host_hub_switch), active ? TRUE : FALSE);
    st->sync_switch_guard = false;
}

void start_or_stop_host(AppState* st, bool enable) {
    if (!enable) {
        st->gamepad_host = nullptr;
        if (st->host) st->host->stop();
        st->host.reset();
        st->host_config_dirty = false;
        if (st->host_apply_btn) gtk_widget_set_visible(st->host_apply_btn, FALSE);
        if (st->hub_apply_btn) gtk_widget_set_visible(st->hub_apply_btn, FALSE);
        set_status_pill(st->host_status_label, "● Offline", false);
        set_status_pill(st->hub_host_pill, "● Host Offline", false);
        set_status_pill(st->devices_host_pill, "● Host Offline", false);
        if (st->nav_host_dot) {
            gtk_widget_remove_css_class(st->nav_host_dot, "status-dot-live");
            gtk_widget_add_css_class(st->nav_host_dot, "status-dot-idle");
        }
        if (st->conn_client_sub) {
            gtk_label_set_text(GTK_LABEL(st->conn_client_sub), "Host stopped.");
        }
        if (st->disconnect_btn) gtk_widget_set_sensitive(st->disconnect_btn, FALSE);
        if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Offline");
        if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
        if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
        if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");
        return;
    }

    st->gamepad_host = nullptr;
    auto backend = novadesk::create_linux_host_backend(false);
    auto enc = std::make_unique<novadesk::FFmpegVideoEncoder>();
    auto aud = std::make_unique<novadesk::PulseAudioCapture>();

    st->host = std::make_unique<novadesk::HostEngine>(
        std::move(backend.capture), std::move(enc), std::move(backend.input),
        std::move(aud), std::move(backend.clipboard));
    auto gp_host = std::make_unique<novadesk::LinuxGamepadHost>();
    st->gamepad_host = gp_host.get();
    auto alive = st->alive;
    gp_host->set_uhid_needed_callback([st, alive]() {
        if (alive && alive->load()) {
            auto* ctx = new InputSetupIdleCtx{st, alive};
            g_idle_add(on_uhid_needed_idle, ctx);
        }
    });
    st->host->set_gamepad_host(std::move(gp_host));
    st->host->set_audio_encoder(std::make_unique<novadesk::OpusAudioEncoder>());
    st->host->set_mic_sink(std::make_unique<novadesk::PulseVirtualMicSink>());
    st->host->set_mic_decoder(std::make_unique<novadesk::OpusAudioDecoder>());
    st->host->on_file_transfer = [st](const novadesk::FileTransferEvent& ev) {
        handle_file_transfer_event(st, ev);
    };

    novadesk::HostOptions opts;
    opts.os_name = "linux";
    opts.pin = st->current_pin.empty() ? novadesk::load_or_create_host_pin() : st->current_pin;
    opts.display_index = static_cast<uint16_t>(gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_disp_dd)));
    int fps_vals[5] = {30, 60, 75, 120, 144};
    guint fps_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_fps_dd));
    opts.default_fps = static_cast<uint16_t>(fps_vals[fps_idx < 5 ? fps_idx : 1]);
    opts.default_bitrate_kbps =
        static_cast<uint32_t>(gtk_range_get_value(GTK_RANGE(st->host_bitrate_scale)) * 1000);
    guint cidx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_codec_dd));
    if (cidx == 1) opts.default_codec = novadesk::VideoCodec::HEVC;
    else if (cidx == 2) opts.default_codec = novadesk::VideoCodec::AV1;
    else opts.default_codec = novadesk::VideoCodec::H264;

    guint bidx = st->host_backend_dd ? gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_backend_dd)) : 0;
    if (bidx == 1) opts.encoder_pref = novadesk::EncoderBackendPref::VULKAN;
    else if (bidx == 2) opts.encoder_pref = novadesk::EncoderBackendPref::VAAPI;
    else if (bidx == 3) opts.encoder_pref = novadesk::EncoderBackendPref::NVENC;
    else if (bidx == 4) {
        opts.encoder_pref = novadesk::EncoderBackendPref::SOFTWARE;
        opts.prefer_hw = false;
    } else {
        opts.encoder_pref = novadesk::EncoderBackendPref::AUTO;
        opts.prefer_hw = true;
    }

    if (st->host_chroma_dd) {
        opts.chroma = (gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_chroma_dd)) == 1)
                          ? novadesk::ChromaFormat::YUV444
                          : novadesk::ChromaFormat::YUV420;
    }
    if (st->host_hdr_switch && gtk_switch_get_active(GTK_SWITCH(st->host_hdr_switch))) {
        opts.color_depth = novadesk::ColorDepth::BIT10_HDR;
    }
    if (st->host_rc_dd) {
        guint ridx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_rc_dd));
        if (ridx == 1) opts.rc_mode = novadesk::RateControlMode::VBR;
        else if (ridx == 2) opts.rc_mode = novadesk::RateControlMode::CQP;
        else opts.rc_mode = novadesk::RateControlMode::CBR;
    }
    if (st->host_abr_switch) {
        opts.abr_enabled = gtk_switch_get_active(GTK_SWITCH(st->host_abr_switch));
    }
    if (st->host_fec_dd) {
        guint fidx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_fec_dd));
        if (fidx == 1) opts.fec_mode = novadesk::FecMode::OFF;
        else if (fidx == 2) opts.fec_mode = novadesk::FecMode::STRONG;
        else opts.fec_mode = novadesk::FecMode::AUTO;
    }
    opts.enable_audio = gtk_switch_get_active(GTK_SWITCH(st->host_audio_switch));
    opts.mute_host_audio = st->host_mute_speakers_switch &&
                           gtk_switch_get_active(GTK_SWITCH(st->host_mute_speakers_switch));
    opts.intra_refresh = st->host_intra_refresh_switch &&
                         gtk_switch_get_active(GTK_SWITCH(st->host_intra_refresh_switch));
    opts.default_permissions = st->default_permissions;
    if (st->relay_server_entry) {
        std::string rspec = gtk_editable_get_text(GTK_EDITABLE(st->relay_server_entry));
        novadesk::parse_host_port(rspec, novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
    }
    if (st->relay_token_entry) {
        opts.relay_token = gtk_editable_get_text(GTK_EDITABLE(st->relay_token_entry));
    }
    if (st->host_vdisp_mode_dd) {
        guint vidx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_vdisp_mode_dd));
        if (vidx == 1) opts.virtual_display_mode = 1;
        else if (vidx == 2) opts.virtual_display_mode = 0;
        else opts.virtual_display_mode = 2;
    }
    resolve_host_override(st, opts.override_width, opts.override_height);

    auto parse_port_or = [](GtkWidget* entry, uint16_t fallback) -> uint16_t {
        if (!entry) return fallback;
        long p = std::strtol(gtk_editable_get_text(GTK_EDITABLE(entry)), nullptr, 10);
        return (p >= 1024 && p <= 65535) ? static_cast<uint16_t>(p) : fallback;
    };
    opts.tcp_port = parse_port_or(st->host_tcp_port_entry, novadesk::kControlPort);
    opts.udp_port = parse_port_or(st->host_udp_port_entry, novadesk::kMediaPort);
    bool started = st->host->start(opts);
    if (!started && opts.tcp_port == novadesk::kControlPort) {
        opts.tcp_port = 47995;
        opts.udp_port = 47996;
        started = st->host->start(opts);
    }

    if (started) {
        st->active_host_port = opts.tcp_port;
        st->host_config_dirty = false;
        if (st->host_apply_btn) gtk_widget_set_visible(st->host_apply_btn, FALSE);
        if (st->hub_apply_btn) gtk_widget_set_visible(st->hub_apply_btn, FALSE);
        auto ips = novadesk::get_local_lan_ips();
        std::string lan = ips.empty() ? std::string("127.0.0.1") : ips[0];
        std::string hdr_sub = st->local_remote_id_str + " · " + lan;
        if (st->host_sub_label) gtk_label_set_text(GTK_LABEL(st->host_sub_label), hdr_sub.c_str());
        if (st->ip_label) gtk_label_set_text(GTK_LABEL(st->ip_label), "Downloads · ~/Downloads/RaguDesk");
        if (st->bottom_bar_label) {
            std::string bbar = (st->vk_available ? "Vulkan Video" : "VAAPI / SW") +
                               std::string("  ·  LAN Direct Ready (Port ") +
                               std::to_string(opts.tcp_port) + "/" + std::to_string(opts.udp_port) + ")";
            gtk_label_set_text(GTK_LABEL(st->bottom_bar_label), bbar.c_str());
        }

        std::string pill = "● Online · " + std::to_string(opts.tcp_port);
        set_status_pill(st->host_status_label, pill.c_str(), true);
        std::string dp = "● Host Live :" + std::to_string(opts.tcp_port);
        set_status_pill(st->hub_host_pill, dp.c_str(), true);
        set_status_pill(st->devices_host_pill, dp.c_str(), true);
        if (st->nav_host_dot) {
            gtk_widget_remove_css_class(st->nav_host_dot, "status-dot-idle");
            gtk_widget_add_css_class(st->nav_host_dot, "status-dot-live");
        }
        if (st->relay_lan_val) {
            std::string ltxt = "UDP Port " + std::to_string(opts.tcp_port) + " · Active";
            gtk_label_set_text(GTK_LABEL(st->relay_lan_val), ltxt.c_str());
        }

        if (st->relay_transport_label) {
            std::string tinfo = "LAN Direct UDP · Active (Port " + std::to_string(opts.tcp_port) +
                                " / Discovery " + std::to_string(novadesk::kDiscoveryPort) + ")";
            gtk_label_set_text(GTK_LABEL(st->relay_transport_label), tinfo.c_str());
        }
    } else {
        st->gamepad_host = nullptr;
        st->host.reset();
        st->host_config_dirty = false;
        if (st->host_apply_btn) gtk_widget_set_visible(st->host_apply_btn, FALSE);
        if (st->hub_apply_btn) gtk_widget_set_visible(st->hub_apply_btn, FALSE);
        sync_host_switches(st, false);
        set_status_pill(st->host_status_label, "● Port Busy", false);
        set_status_pill(st->hub_host_pill, "● Port Busy", false);
        set_status_pill(st->devices_host_pill, "● Port Busy", false);
        if (st->nav_host_dot) {
            gtk_widget_remove_css_class(st->nav_host_dot, "status-dot-live");
            gtk_widget_add_css_class(st->nav_host_dot, "status-dot-idle");
        }
    }
}

gboolean on_host_switch_state(GtkSwitch*, gboolean state, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->sync_switch_guard) return FALSE;
    bool en = (state != FALSE);
    sync_host_switches(st, en);
    start_or_stop_host(st, en);
    return FALSE;
}

void on_host_apply_restart_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    start_or_stop_host(st, false);
    start_or_stop_host(st, true);
    if (st->host && st->host->is_running()) {
        sync_host_switches(st, true);
        st->bottom_bar_flash_msg = "● Host restarted with updated v2.0 stream pipeline";
        st->bottom_bar_flash_until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        if (st->bottom_bar_label) {
            gtk_label_set_text(GTK_LABEL(st->bottom_bar_label), st->bottom_bar_flash_msg.c_str());
            gtk_widget_add_css_class(st->bottom_bar_label, "bottom-bar-ok");
        }
    }
}

void on_regen_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    std::string np = novadesk::generate_random_pin();
    novadesk::save_host_pin(np);
    set_pin_display(st, np);
    if (st->host) st->host->set_pin(np);
}

void rebuild_trusted_clients_list(AppState* st, bool force = false);

std::string systemd_user_unit_path() {
    const char* xdg_cfg = std::getenv("XDG_CONFIG_HOME");
    std::string cfg_root;
    if (xdg_cfg && *xdg_cfg) {
        cfg_root = xdg_cfg;
    } else if (const char* home = std::getenv("HOME")) {
        cfg_root = std::string(home) + "/.config";
    }
    if (cfg_root.empty()) return {};
    return cfg_root + "/systemd/user/ragudesk.service";
}

bool is_systemd_user_service_enabled() {
    int rc = std::system("systemctl --user is-enabled ragudesk.service >/dev/null 2>&1");
    return rc == 0;
}

std::string build_diagnostic_probe_report(AppState* st, bool full_encoder_probe) {
    std::ostringstream oss;
    struct utsname uts{};
    if (::uname(&uts) == 0) {
        oss << "OS / Kernel   : " << uts.sysname << " " << uts.release << " (" << uts.machine << ")\n";
    }
    const char* xsess = std::getenv("XDG_SESSION_TYPE");
    const char* wdisp = std::getenv("WAYLAND_DISPLAY");
    const char* disp = std::getenv("DISPLAY");
    oss << "Session       : " << (xsess ? xsess : "unknown")
        << " | WAYLAND_DISPLAY=" << (wdisp ? wdisp : "none")
        << " | DISPLAY=" << (disp ? disp : "none") << "\n";

    auto vk = novadesk::probe_vulkan_gpu();
    if (vk.vulkan_available && vk.hw_device_index >= 0) {
        oss << "Vulkan GPU    : " << vk.device_name << " (idx=" << vk.hw_device_index << ")\n";
        oss << "Vulkan Video  : Enc[h264=" << (vk.has_encode_h264 ? "yes" : "no")
            << ", hevc=" << (vk.has_encode_hevc ? "yes" : "no")
            << ", av1=" << (vk.has_encode_av1 ? "yes" : "no")
            << ", intra=" << (vk.has_encode_intra_refresh ? "yes" : "no")
            << "] Dec[h264=" << (vk.has_decode_h264 ? "yes" : "no")
            << ", hevc=" << (vk.has_decode_hevc ? "yes" : "no")
            << ", av1=" << (vk.has_decode_av1 ? "yes" : "no")
            << "] DMA-BUF=" << (vk.has_dmabuf_import ? "ready" : "no") << "\n";
    } else {
        oss << "Vulkan GPU    : Unavailable (" << (vk.detail.empty() ? "no HW adapter" : vk.detail) << ")\n";
    }

    auto va_nodes = novadesk::enumerate_vaapi_render_nodes();
    oss << "DRM/VAAPI     : ";
    if (va_nodes.empty()) {
        oss << "none\n";
    } else {
        for (size_t i = 0; i < va_nodes.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << va_nodes[i] << (::access(va_nodes[i].c_str(), R_OK | W_OK) == 0 ? "(rw)" : "(ro/denied)");
        }
        oss << "\n";
    }
    oss << "Input/Gamepad : /dev/uinput=" << (::access("/dev/uinput", R_OK | W_OK) == 0 ? "rw" : "denied")
        << " | /dev/uhid=" << (::access("/dev/uhid", R_OK | W_OK) == 0 ? "rw" : "denied")
        << " | Opus=" << (novadesk::OpusAudioEncoder::is_compiled() ? "yes" : "no") << "\n";

    if (st && !st->displays.empty()) {
        oss << "Displays      : " << st->displays.size() << " output(s)";
        for (size_t i = 0; i < st->displays.size(); ++i) {
            oss << " [" << st->displays[i].name << " " << st->displays[i].width << "x" << st->displays[i].height << "]";
        }
        oss << "\n";
    }

    if (full_encoder_probe) {
        auto probes = novadesk::probe_linux_encoders(1280, 720, 60);
        oss << "Encoders      : ";
        bool first = true;
        for (const auto& p : probes) {
            if (p.init_ok) {
                if (!first) oss << ", ";
                oss << p.name << (p.is_hardware ? "[HW]" : "[SW]");
                first = false;
            }
        }
        if (first) oss << "none";
        oss << "\n";
    } else {
        oss << "Encoders      : Click 'Run Probe' to run full live init test across Vulkan/VAAPI/NVENC/x264.\n";
    }
    return oss.str();
}

void on_run_diag_probe_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->cached_diag_report = build_diagnostic_probe_report(st, true);
    if (st->diag_report_label) {
        gtk_label_set_text(GTK_LABEL(st->diag_report_label), st->cached_diag_report.c_str());
    }
}

void on_copy_diag_report_clicked(GtkButton* btn, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->cached_diag_report = build_diagnostic_probe_report(st, true);
    if (st->diag_report_label) {
        gtk_label_set_text(GTK_LABEL(st->diag_report_label), st->cached_diag_report.c_str());
    }
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    gdk_clipboard_set_text(cb, st->cached_diag_report.c_str());
    gtk_button_set_label(btn, "Copied!");
    if (st->copy_reset_timer) g_source_remove(st->copy_reset_timer);
    st->copy_reset_timer = g_timeout_add_seconds(2, +[](gpointer ud) -> gboolean {
        auto* s = static_cast<AppState*>(ud);
        s->copy_reset_timer = 0;
        if (s->drawer_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(s->drawer_rid_copy_btn), "Copy");
        if (s->relay_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(s->relay_rid_copy_btn), "Copy ID");
        if (s->hub_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(s->hub_rid_copy_btn), "Copy");
        if (s->diag_copy_btn) gtk_button_set_label(GTK_BUTTON(s->diag_copy_btn), "Copy Report");
        return G_SOURCE_REMOVE;
    }, st);
}

gboolean on_unattended_switch_state(GtkSwitch*, gboolean state, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->updating_unattended) return FALSE;
    std::string unit_path = systemd_user_unit_path();
    if (unit_path.empty()) return FALSE;

    if (state) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(unit_path).parent_path(), ec);
        std::string app_bin = (std::filesystem::path(st->exe_dir) / "ragudesk").string();
        if (!std::filesystem::exists(app_bin)) app_bin = "ragudesk";
        std::string work_dir = std::filesystem::path(app_bin).parent_path().string();
        if (work_dir.empty()) work_dir = st->exe_dir;

        std::ofstream ofs(unit_path, std::ios::trunc);
        if (ofs.is_open()) {
            ofs << "[Unit]\n"
                << "Description=RaguDesk 2.0 Native Remote Desktop (Vulkan Video + Wayland Host & Launcher)\n"
                << "After=pipewire-pulse.socket graphical-session.target\n\n"
                << "[Service]\n"
                << "Type=simple\n"
                << "WorkingDirectory=" << work_dir << "\n"
                << "ExecStart=" << app_bin << "\n"
                << "Restart=on-failure\n"
                << "RestartSec=3\n\n"
                << "[Install]\n"
                << "WantedBy=graphical-session.target\n";
            ofs.close();
            (void)std::system("systemctl --user daemon-reload >/dev/null 2>&1 && systemctl --user enable ragudesk.service >/dev/null 2>&1");
        }
    } else {
        (void)std::system("systemctl --user disable ragudesk.service >/dev/null 2>&1");
        (void)std::system("systemctl --user daemon-reload >/dev/null 2>&1");
    }

    if (st->settings_unattended_label) {
        bool en = is_systemd_user_service_enabled();
        gtk_label_set_text(GTK_LABEL(st->settings_unattended_label),
                           en ? "Enabled (systemd --user)" : "Disabled");
    }
    return FALSE;
}

void on_revoke_single_client_clicked(GtkButton* btn, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    const char* cid = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "client-id"));
    if (!cid || !*cid) return;
    if (st->host) (void)st->host->revoke_trusted_client(cid);
    else (void)novadesk::remove_trusted_client(cid);
    rebuild_trusted_clients_list(st, true);
}

void rebuild_trusted_clients_list(AppState* st, bool force) {
    if (!st) return;
    auto tc = novadesk::list_trusted_clients();
    std::string tstr = std::to_string(tc.size()) + (tc.size() == 1 ? " paired device" : " paired devices");
    if (st->trusted_label) gtk_label_set_text(GTK_LABEL(st->trusted_label), tstr.c_str());
    if (st->settings_trusted_label) gtk_label_set_text(GTK_LABEL(st->settings_trusted_label), tstr.c_str());

    if (!st->settings_trusted_list_box) return;
    std::string sig;
    for (const auto& c : tc) {
        sig += c.client_id + "|" + c.client_name + ";";
    }
    if (!force && sig == st->last_trusted_sig) return;
    st->last_trusted_sig = sig;

    while (GtkWidget* ch = gtk_widget_get_first_child(st->settings_trusted_list_box)) {
        gtk_box_remove(GTK_BOX(st->settings_trusted_list_box), ch);
    }
    if (tc.empty()) {
        GtkWidget* emp = gtk_label_new("No paired clients yet — pair via 6-digit PIN.");
        gtk_widget_add_css_class(emp, "subtitle");
        gtk_widget_set_halign(emp, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(st->settings_trusted_list_box), emp);
        gtk_widget_set_visible(st->settings_trusted_list_box, TRUE);
        return;
    }
    gtk_widget_set_visible(st->settings_trusted_list_box, TRUE);
    for (const auto& c : tc) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        std::string short_id = (c.client_id.size() > 12) ? (c.client_id.substr(0, 12) + "…") : c.client_id;
        std::string lbl_txt = (c.client_name.empty() ? "Unknown Device" : c.client_name) + " · " + short_id;
        GtkWidget* lbl = gtk_label_new(lbl_txt.c_str());
        gtk_widget_add_css_class(lbl, "mono-info");
        gtk_widget_set_halign(lbl, GTK_ALIGN_START);
        gtk_widget_set_hexpand(lbl, TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);

        GtkWidget* btn = gtk_button_new_with_label("Revoke");
        gtk_widget_add_css_class(btn, "action-btn");
        g_object_set_data_full(G_OBJECT(btn), "client-id", g_strdup(c.client_id.c_str()), g_free);
        g_signal_connect(btn, "clicked", G_CALLBACK(on_revoke_single_client_clicked), st);

        gtk_box_append(GTK_BOX(row), lbl);
        gtk_box_append(GTK_BOX(row), btn);
        gtk_box_append(GTK_BOX(st->settings_trusted_list_box), row);
    }
}

void on_revoke_paired_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host) st->host->revoke_trusted_clients();
    else novadesk::clear_trusted_clients();
    rebuild_trusted_clients_list(st, true);
}

void on_copy_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    gdk_clipboard_set_text(cb, st->current_pin.c_str());
}

void on_disconnect_client_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host) st->host->disconnect_client();
}

void on_connect_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    spawn_client_process(
        st,
        gtk_editable_get_text(GTK_EDITABLE(st->client_ip_entry)),
        gtk_editable_get_text(GTK_EDITABLE(st->client_port_entry)),
        gtk_editable_get_text(GTK_EDITABLE(st->client_pin_entry)));
}

void on_refresh_disc_clicked(GtkButton*, gpointer user_data) {
    static_cast<AppState*>(user_data)->scanner.send_probe();
}

struct StunUiResult {
    AppState* st;
    std::shared_ptr<std::atomic<bool>> alive;
    std::string text;
    std::string card_text;
};

void on_test_stun_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->relay_transport_label) {
        gtk_label_set_text(GTK_LABEL(st->relay_transport_label), "Probing STUN NAT mapping...");
    }
    if (st->relay_nat_val) {
        gtk_label_set_text(GTK_LABEL(st->relay_nat_val), "Probing RFC 5389...");
    }
    auto alive = st->alive;
    std::thread([st, alive]() {
        novadesk::UdpSocket sock;
        novadesk::NatProbeResult np{};
        if (sock.bind_any(0)) {
            np = novadesk::probe_nat_type(sock, "stun.l.google.com", 19302,
                                          "stun.cloudflare.com", 3478, 1500);
        }
        auto* ctx = new StunUiResult{
            st, alive,
            np.ok ? ("Public UDP: " + np.public_ip + ":" + std::to_string(np.public_port) +
                     " — " + np.summary)
                  : "STUN UDP unreachable (Zero-Knowledge Relay TCP/UDP bridge ready)",
            np.ok ? (np.public_ip + ":" + std::to_string(np.public_port))
                  : "Relay Bridge Ready"
        };
        g_idle_add(+[](gpointer p) -> gboolean {
            std::unique_ptr<StunUiResult> res(static_cast<StunUiResult*>(p));
            if (res->alive && res->alive->load() && res->st) {
                if (res->st->relay_transport_label) {
                    gtk_label_set_text(GTK_LABEL(res->st->relay_transport_label), res->text.c_str());
                }
                if (res->st->relay_nat_val) {
                    gtk_label_set_text(GTK_LABEL(res->st->relay_nat_val), res->card_text.c_str());
                }
            }
            return G_SOURCE_REMOVE;
        }, ctx);
    }).detach();
}

void on_relay_endpoint_changed(GtkEditable* ed, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!st->relay_wan_val) return;
    const char* txt = gtk_editable_get_text(ed);
    std::string s = txt ? txt : "";
    if (s.empty()) {
        gtk_label_set_text(GTK_LABEL(st->relay_wan_val), "Optional Self-Host");
    } else {
        gtk_label_set_text(GTK_LABEL(st->relay_wan_val), ("Configured · " + s).c_str());
    }
}

void on_relay_connect_rid_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!st->relay_target_rid_entry) return;
    std::string rid = gtk_editable_get_text(GTK_EDITABLE(st->relay_target_rid_entry));
    std::string pin = st->relay_target_pin_entry
                          ? gtk_editable_get_text(GTK_EDITABLE(st->relay_target_pin_entry))
                          : "";
    if (rid.empty()) {
        if (st->relay_status_label) {
            gtk_label_set_text(GTK_LABEL(st->relay_status_label), "Enter target Remote ID (RD-XXXX-XXXX) to connect.");
        }
        return;
    }
    spawn_client_process(st, rid, "47989", pin);
}

std::string to_lower_str(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

std::string format_os_badge(const std::string& raw_os) {
    std::string lo = to_lower_str(raw_os);
    if (lo.find("win") != std::string::npos) return "Windows";
    if (lo.find("mac") != std::string::npos || lo.find("darwin") != std::string::npos) return "macOS";
    if (lo.find("linux") != std::string::npos) return "Linux";
    return raw_os.empty() ? "Desktop" : raw_os;
}

std::string os_asset_key(const std::string& raw_os) {
    std::string lo = to_lower_str(raw_os);
    if (lo.find("win") != std::string::npos) return "windows";
    if (lo.find("mac") != std::string::npos || lo.find("darwin") != std::string::npos) return "macos";
    if (lo.find("linux") != std::string::npos) return "linux";
    return "generic";
}

std::string find_device_thumb(const std::string& host_id, const std::string& ip) {
    if (!host_id.empty() && novadesk::has_device_thumbnail(host_id)) {
        return novadesk::device_thumbnail_path(host_id);
    }
    if (!ip.empty() && novadesk::has_device_thumbnail(ip)) {
        return novadesk::device_thumbnail_path(ip);
    }
    return {};
}

bool is_loopback_ip(const std::string& ip) {
    return ip.rfind("127.", 0) == 0 || ip == "::1" || ip == "localhost";
}

bool is_self_ip(const std::string& ip, const std::vector<std::string>& local_ips) {
    if (ip == "127.0.0.1" || ip == "::1") return true;
    return std::find(local_ips.begin(), local_ips.end(), ip) != local_ips.end();
}

std::vector<novadesk::DiscoveredHost> deduplicate_discovered_hosts(
    const std::vector<novadesk::DiscoveredHost>& raw) {
    std::vector<novadesk::DiscoveredHost> out;
    std::unordered_map<std::string, size_t> key_to_idx;
    out.reserve(raw.size());

    for (const auto& h : raw) {
        std::string key = !h.host_id.empty()
            ? ("id:" + h.host_id)
            : ("ep:" + h.hostname + ":" + std::to_string(h.tcp_port));
        auto it = key_to_idx.find(key);
        if (it == key_to_idx.end()) {
            key_to_idx[key] = out.size();
            out.push_back(h);
        } else {
            auto& cur = out[it->second];
            bool cur_lo = is_loopback_ip(cur.ip);
            bool new_lo = is_loopback_ip(h.ip);
            bool prefer_new = false;
            if (cur_lo && !new_lo) {
                prefer_new = true;
            } else if (cur_lo == new_lo) {
                if (h.rtt_ms > 0.0 && (cur.rtt_ms <= 0.0 || h.rtt_ms < cur.rtt_ms)) {
                    prefer_new = true;
                }
            }
            if (prefer_new) {
                novadesk::DiscoveredHost merged = h;
                if (merged.hostname.empty()) merged.hostname = cur.hostname;
                if (merged.os_name.empty()) merged.os_name = cur.os_name;
                if (merged.encoder.empty()) merged.encoder = cur.encoder;
                if (merged.mac_address.empty()) merged.mac_address = cur.mac_address;
                if (merged.width == 0 && cur.width > 0) {
                    merged.width = cur.width;
                    merged.height = cur.height;
                }
                if (merged.rtt_history.size() < cur.rtt_history.size()) {
                    merged.rtt_history = cur.rtt_history;
                }
                cur = std::move(merged);
            } else {
                if (cur.hostname.empty()) cur.hostname = h.hostname;
                if (cur.os_name.empty()) cur.os_name = h.os_name;
                if (cur.encoder.empty()) cur.encoder = h.encoder;
                if (cur.mac_address.empty()) cur.mac_address = h.mac_address;
                if (cur.width == 0 && h.width > 0) {
                    cur.width = h.width;
                    cur.height = h.height;
                }
                if (cur.rtt_history.size() < h.rtt_history.size()) {
                    cur.rtt_history = h.rtt_history;
                }
            }
        }
    }
    return out;
}

std::vector<DeviceCardModel> build_merged_device_cards(AppState* st,
                                                       const std::vector<novadesk::DiscoveredHost>& hosts_raw,
                                                       size_t* out_online_peers = nullptr) {
    auto hosts_copy = deduplicate_discovered_hosts(hosts_raw);
    auto local_ips = novadesk::get_local_lan_ips();

    std::vector<DeviceCardModel> out;
    std::vector<bool> matched(hosts_copy.size(), false);
    auto saved = novadesk::list_saved_devices();

    for (auto d : saved) {
        DeviceCardModel m;
        m.key = !d.host_id.empty() ? d.host_id : d.ip;
        m.host_id = d.host_id;
        m.display_id = novadesk::format_remote_id(m.key);
        m.hostname = d.hostname.empty() ? d.ip : d.hostname;
        m.os_name = d.os_name;
        m.ip = d.ip;
        m.port = d.port ? d.port : novadesk::kControlPort;
        m.encoder = d.encoder;
        m.width = d.width;
        m.height = d.height;
        m.mac_address = d.mac_address;
        m.route_mode = d.route_mode.empty() ? "lan" : d.route_mode;
        m.paired = true;

        for (size_t i = 0; i < hosts_copy.size(); ++i) {
            const auto& h = hosts_copy[i];
            if ((!h.host_id.empty() && h.host_id == d.host_id) || h.ip == d.ip) {
                matched[i] = true;
                m.online = true;
                // Preserve saved "remote" route_mode if explicitly configured; otherwise default "lan"
                if (m.route_mode != "remote") {
                    m.route_mode = "lan";
                }
                m.ip = h.ip;
                m.port = h.tcp_port;
                m.hostname = h.hostname.empty() ? m.hostname : h.hostname;
                m.os_name = h.os_name.empty() ? m.os_name : h.os_name;
                m.encoder = h.encoder.empty() ? m.encoder : h.encoder;
                if (h.width > 0 && h.height > 0) {
                    m.width = h.width;
                    m.height = h.height;
                }
                if (!h.mac_address.empty()) m.mac_address = h.mac_address;
                m.rtt_ms = h.rtt_ms;
                m.rtt_history = h.rtt_history;
                if (h.ip != d.ip || h.tcp_port != d.port ||
                    (!h.mac_address.empty() && h.mac_address != d.mac_address) ||
                    (!h.encoder.empty() && h.encoder != d.encoder) ||
                    (h.width > 0 && h.width != d.width) || (h.height > 0 && h.height != d.height)) {
                    d.ip = h.ip;
                    d.port = h.tcp_port;
                    if (!h.mac_address.empty()) d.mac_address = h.mac_address;
                    if (!h.encoder.empty()) d.encoder = h.encoder;
                    if (h.width > 0) d.width = h.width;
                    if (h.height > 0) d.height = h.height;
                    if (d.route_mode.empty()) d.route_mode = "lan";
                    novadesk::upsert_saved_device(d);
                }
                break;
            }
        }
        m.thumb_path = find_device_thumb(m.host_id, m.ip);
        out.push_back(std::move(m));
    }

    for (size_t i = 0; i < hosts_copy.size(); ++i) {
        if (matched[i]) continue;
        const auto& h = hosts_copy[i];
        // Skip unmatched self-beacons from this machine (local host & loopback mirrors)
        if ((!st->local_host_id.empty() && h.host_id == st->local_host_id) ||
            is_self_ip(h.ip, local_ips)) {
            continue;
        }
        DeviceCardModel m;
        m.key = !h.host_id.empty() ? h.host_id : (h.ip + ":" + std::to_string(h.tcp_port));
        m.host_id = h.host_id;
        m.display_id = novadesk::format_remote_id(!h.host_id.empty() ? h.host_id : h.ip);
        m.hostname = h.hostname.empty() ? h.ip : h.hostname;
        m.os_name = h.os_name;
        m.ip = h.ip;
        m.port = h.tcp_port;
        m.encoder = h.encoder;
        m.width = h.width;
        m.height = h.height;
        m.mac_address = h.mac_address;
        m.route_mode = "lan";
        m.online = true;
        m.paired = false;
        m.rtt_ms = h.rtt_ms;
        m.rtt_history = h.rtt_history;
        m.thumb_path = find_device_thumb(m.host_id, m.ip);
        out.push_back(std::move(m));
    }

    if (out_online_peers) {
        size_t online_cnt = 0;
        for (const auto& m : out) {
            if (m.online) ++online_cnt;
        }
        *out_online_peers = online_cnt;
    }

    // Filter + Search
    std::string q = to_lower_str(st->device_search);
    std::vector<DeviceCardModel> filtered;
    filtered.reserve(out.size());
    for (auto& m : out) {
        if (st->device_filter == 1 && !m.online) continue;
        if (st->device_filter == 2 && !(m.online && m.route_mode != "remote")) continue;
        if (st->device_filter == 3 && m.route_mode != "remote") continue;
        if (!q.empty()) {
            std::string hay = to_lower_str(m.hostname + " " + m.os_name + " " +
                                           m.display_id + " " + m.ip + " " + m.encoder);
            if (hay.find(q) == std::string::npos) continue;
        }
        filtered.push_back(std::move(m));
    }
    return filtered;
}

std::string build_cards_signature(AppState* st, const std::vector<DeviceCardModel>& cards) {
    std::string sig = std::to_string(st->device_filter) + "|" + st->device_search + "|";
    std::error_code ec;
    for (const auto& c : cards) {
        long long mt = 0;
        if (!c.thumb_path.empty()) {
            auto ft = std::filesystem::last_write_time(c.thumb_path, ec);
            if (!ec) mt = ft.time_since_epoch().count();
        }
        sig += c.key + ":" + (c.online ? "1" : "0") + ":" + c.route_mode + ":" +
               c.encoder + ":" + std::to_string(c.width) + "x" + std::to_string(c.height) +
               ":" + c.mac_address + ":" + std::to_string(mt) + ";";
    }
    return sig;
}

void on_card_connect_clicked(GtkButton* btn, gpointer ud);
void on_card_files_clicked(GtkButton* btn, gpointer ud);
void on_card_wake_clicked(GtkButton* btn, gpointer ud);

size_t rebuild_devices_grid(AppState* st, const std::vector<novadesk::DiscoveredHost>& hosts_copy, bool force) {
    if (!st->devices_flowbox) return 0;
    size_t online_peers = 0;
    auto cards = build_merged_device_cards(st, hosts_copy, &online_peers);
    std::string sig = build_cards_signature(st, cards);

    if (!force && sig == st->last_cards_sig) {
        // Update live RTT numbers & sparklines smoothly in-place without rebuilding widgets
        for (const auto& c : cards) {
            for (auto& sp : st->card_spark_states) {
                if (sp->card_key == c.key) {
                    sp->samples = c.rtt_history;
                    if (sp->da) gtk_widget_queue_draw(sp->da);
                    if (sp->rtt_label && c.online) {
                        char rbuf[32];
                        if (c.rtt_ms > 0.0) std::snprintf(rbuf, sizeof(rbuf), "%.1f ms", c.rtt_ms);
                        else std::snprintf(rbuf, sizeof(rbuf), "LAN");
                        gtk_label_set_text(GTK_LABEL(sp->rtt_label), rbuf);
                    }
                    break;
                }
            }
        }
        return online_peers;
    }

    st->last_cards_sig = std::move(sig);
    st->card_spark_states.clear();

    GtkWidget* child = gtk_widget_get_first_child(st->devices_flowbox);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_flow_box_remove(GTK_FLOW_BOX(st->devices_flowbox), child);
        child = next;
    }

    if (cards.empty()) {
        gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 1);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 1);
        GtkWidget* empty_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(empty_card, "card-surface");
        GtkWidget* t = gtk_label_new("Scanning local network for RaguDesk devices...");
        gtk_widget_add_css_class(t, "card-title");
        gtk_widget_set_halign(t, GTK_ALIGN_START);
        GtkWidget* sub = gtk_label_new("Make sure RaguDesk Host is running on Mac/Linux or open + Quick Connect to pair via IP + PIN.");
        gtk_widget_add_css_class(sub, "subtitle");
        gtk_label_set_wrap(GTK_LABEL(sub), TRUE);
        gtk_widget_set_halign(sub, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(empty_card), t);
        gtk_box_append(GTK_BOX(empty_card), sub);
        gtk_flow_box_append(GTK_FLOW_BOX(st->devices_flowbox), empty_card);
        return online_peers;
    }

    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 2);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 2);

    for (const auto& c : cards) {
        GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(card, "device-card");

        std::string tip = c.hostname + " (" + c.display_id + ")";
        if (!c.ip.empty()) tip += "\nAddress: " + c.ip + ":" + std::to_string(c.port);
        if (!c.mac_address.empty()) tip += "\nMAC: " + c.mac_address;
        gtk_widget_set_tooltip_text(card, tip.c_str());

        bool is_remote = (c.route_mode == "remote");

        // 1. Header Row: Hostname + Inline Route/RTT/Codec Pill
        GtkWidget* r1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* hname = gtk_label_new(c.hostname.c_str());
        gtk_widget_add_css_class(hname, "card-title");
        gtk_label_set_ellipsize(GTK_LABEL(hname), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(hname, TRUE);
        gtk_widget_set_halign(hname, GTK_ALIGN_START);
        gtk_widget_set_valign(hname, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(r1), hname);

        std::string pill_txt;
        if (!c.online) {
            pill_txt = "Offline · Wake PC";
        } else {
            char rbuf[32];
            if (c.rtt_ms > 0.0) std::snprintf(rbuf, sizeof(rbuf), "%.1f ms", c.rtt_ms);
            else std::snprintf(rbuf, sizeof(rbuf), "LAN");
            pill_txt = std::string(rbuf) + (is_remote ? " · P2P" : " · LAN");
            if (!c.encoder.empty()) pill_txt += " · " + c.encoder;
        }
        GtkWidget* status_pill = gtk_label_new(pill_txt.c_str());
        gtk_widget_add_css_class(status_pill,
                                 !c.online ? "badge-offline-inline"
                                           : (is_remote ? "badge-remote-inline" : "badge-lan-inline"));
        gtk_widget_set_valign(status_pill, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(r1), status_pill);
        gtk_box_append(GTK_BOX(card), r1);

        // 2. Desktop Preview Overlay (124px high via Cairo DrawingArea)
        GtkWidget* overlay = gtk_overlay_new();
        gtk_widget_add_css_class(overlay, "device-preview-wrap");
        gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);
        gtk_widget_set_size_request(overlay, -1, 124);
        gtk_widget_set_vexpand(overlay, FALSE);

        std::string preview_file = c.thumb_path;
        bool is_fallback_art = false;
        std::string os_key = os_asset_key(c.os_name);
        if (preview_file.empty()) {
            std::string art_name = c.online
                ? ("preview-" + std::string(os_key == "generic" ? "linux" : os_key) + ".png")
                : "preview-offline.png";
            preview_file = resolve_device_asset_path(st->exe_dir, art_name);
            is_fallback_art = !preview_file.empty();
        }

        auto* ps = new PreviewImageState();
        ps->online = c.online;
        ps->alpha = (!c.online && !is_fallback_art) ? 0.42 : 1.0;
        ps->surface = load_cairo_surface_from_file(preview_file);

        GtkWidget* preview = gtk_drawing_area_new();
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(preview), 124);
        gtk_widget_set_hexpand(preview, TRUE);
        gtk_widget_set_vexpand(preview, FALSE);
        g_object_set_data_full(G_OBJECT(preview), "preview-state", ps,
                               [](gpointer p) { delete static_cast<PreviewImageState*>(p); });
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(preview), draw_preview_surface, ps, nullptr);
        gtk_overlay_set_child(GTK_OVERLAY(overlay), preview);

        GtkWidget* os_badge = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        gtk_widget_add_css_class(os_badge, "badge-os");
        std::string os_icon_path = resolve_device_asset_path(st->exe_dir, "os-" + os_key + ".png");
        if (!os_icon_path.empty()) {
            GError* ierr = nullptr;
            GFile* igf = g_file_new_for_path(os_icon_path.c_str());
            GdkTexture* itex = gdk_texture_new_from_file(igf, &ierr);
            g_object_unref(igf);
            if (ierr) g_error_free(ierr);
            if (itex) {
                GtkWidget* os_img = gtk_image_new_from_paintable(GDK_PAINTABLE(itex));
                gtk_image_set_pixel_size(GTK_IMAGE(os_img), 14);
                gtk_widget_set_valign(os_img, GTK_ALIGN_CENTER);
                gtk_box_append(GTK_BOX(os_badge), os_img);
                g_object_unref(itex);
            }
        }
        GtkWidget* os_lbl = gtk_label_new(format_os_badge(c.os_name).c_str());
        gtk_widget_set_valign(os_lbl, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(os_badge), os_lbl);
        gtk_widget_set_halign(os_badge, GTK_ALIGN_START);
        gtk_widget_set_valign(os_badge, GTK_ALIGN_START);
        gtk_widget_set_margin_top(os_badge, 8);
        gtk_widget_set_margin_start(os_badge, 8);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), os_badge);
        gtk_box_append(GTK_BOX(card), overlay);

        // 3. Footer Row: Live RTT Sparkline + Connect / Files (or Wake / Files)
        GtkWidget* r3 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
        gtk_widget_set_margin_top(r3, 1);

        if (c.online) {
            auto sp = std::make_unique<DeviceSparkState>();
            sp->card_key = c.key;
            sp->samples = c.rtt_history;
            sp->is_remote = is_remote;
            sp->rtt_label = status_pill;

            GtkWidget* da = gtk_drawing_area_new();
            gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(da), 78);
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(da), 22);
            gtk_widget_set_hexpand(da, TRUE);
            gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(da), draw_device_sparkline, sp.get(), nullptr);
            sp->da = da;
            gtk_box_append(GTK_BOX(r3), da);
            st->card_spark_states.push_back(std::move(sp));

            GtkWidget* conn_btn = gtk_button_new_with_label("Connect");
            gtk_widget_add_css_class(conn_btn, "card-connect-btn");
            g_object_set_data_full(G_OBJECT(conn_btn), "host-ip", g_strdup(c.ip.c_str()), g_free);
            g_object_set_data_full(G_OBJECT(conn_btn), "host-port", g_strdup(std::to_string(c.port).c_str()), g_free);
            g_signal_connect(conn_btn, "clicked", G_CALLBACK(on_card_connect_clicked), st);

            GtkWidget* files_btn = gtk_button_new_with_label("Files");
            gtk_widget_add_css_class(files_btn, "card-files-btn");
            g_object_set_data_full(G_OBJECT(files_btn), "host-ip", g_strdup(c.ip.c_str()), g_free);
            g_object_set_data_full(G_OBJECT(files_btn), "host-port", g_strdup(std::to_string(c.port).c_str()), g_free);
            g_signal_connect(files_btn, "clicked", G_CALLBACK(on_card_files_clicked), st);

            gtk_box_append(GTK_BOX(r3), conn_btn);
            gtk_box_append(GTK_BOX(r3), files_btn);
        } else {
            GtkWidget* id_lbl = gtk_label_new(c.display_id.c_str());
            gtk_widget_add_css_class(id_lbl, "card-id-lbl");
            gtk_label_set_ellipsize(GTK_LABEL(id_lbl), PANGO_ELLIPSIZE_END);
            gtk_widget_set_hexpand(id_lbl, TRUE);
            gtk_widget_set_halign(id_lbl, GTK_ALIGN_START);
            gtk_widget_set_valign(id_lbl, GTK_ALIGN_CENTER);
            gtk_box_append(GTK_BOX(r3), id_lbl);

            GtkWidget* wake_btn = gtk_button_new_with_label("Wake");
            gtk_widget_add_css_class(wake_btn, "card-wake-btn");
            g_object_set_data_full(G_OBJECT(wake_btn), "host-mac", g_strdup(c.mac_address.c_str()), g_free);
            g_object_set_data_full(G_OBJECT(wake_btn), "host-name", g_strdup(c.hostname.c_str()), g_free);
            g_signal_connect(wake_btn, "clicked", G_CALLBACK(on_card_wake_clicked), st);
            gtk_box_append(GTK_BOX(r3), wake_btn);
        }
        gtk_box_append(GTK_BOX(card), r3);
        gtk_flow_box_append(GTK_FLOW_BOX(st->devices_flowbox), card);
    }
    return online_peers;
}

void on_filter_clicked(GtkButton* btn, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "filter-idx"));
    st->device_filter = idx;
    for (int i = 0; i < 4; ++i) {
        if (!st->filter_btns[i]) continue;
        if (i == idx) gtk_widget_add_css_class(st->filter_btns[i], "active");
        else gtk_widget_remove_css_class(st->filter_btns[i], "active");
    }
    std::vector<novadesk::DiscoveredHost> hc;
    {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        hc = st->discovered;
    }
    rebuild_devices_grid(st, hc, true);
}

void on_search_changed(GtkEditable* ed, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    const char* txt = gtk_editable_get_text(ed);
    st->device_search = txt ? txt : "";
    std::vector<novadesk::DiscoveredHost> hc;
    {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        hc = st->discovered;
    }
    rebuild_devices_grid(st, hc, true);
}

void set_active_nav(AppState* st, GtkWidget* active_btn) {
    GtkWidget* btns[4] = {st->nav_hub_btn, st->nav_host_btn, st->nav_relay_btn, st->nav_settings_btn};
    for (GtkWidget* b : btns) {
        if (!b) continue;
        if (b == active_btn) gtk_widget_add_css_class(b, "nav-active");
        else gtk_widget_remove_css_class(b, "nav-active");
    }
}

void on_nav_hub(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "hub");
    set_active_nav(st, st->nav_hub_btn);
}

void on_nav_host(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "host");
    set_active_nav(st, st->nav_host_btn);
}

void on_nav_relay(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "relay");
    set_active_nav(st, st->nav_relay_btn);
}

void on_nav_transfers(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (!st->file_drawer) return;
    bool vis = gtk_widget_get_visible(st->file_drawer);
    gtk_widget_set_visible(st->file_drawer, vis ? FALSE : TRUE);
}

void on_nav_settings(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "settings");
    set_active_nav(st, st->nav_settings_btn);
}

gboolean on_copy_label_reset(gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    st->copy_reset_timer = 0;
    if (st->drawer_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(st->drawer_rid_copy_btn), "Copy");
    if (st->relay_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(st->relay_rid_copy_btn), "Copy ID");
    if (st->hub_rid_copy_btn) gtk_button_set_label(GTK_BUTTON(st->hub_rid_copy_btn), "Copy");
    if (st->diag_copy_btn) gtk_button_set_label(GTK_BUTTON(st->diag_copy_btn), "Copy Report");
    return G_SOURCE_REMOVE;
}

void on_copy_remote_id_clicked(GtkButton* btn, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    gdk_clipboard_set_text(cb, st->local_remote_id_str.c_str());
    if (st->relay_status_label) {
        std::string msg = "Copied " + st->local_remote_id_str + " to clipboard.";
        gtk_label_set_text(GTK_LABEL(st->relay_status_label), msg.c_str());
    }
    gtk_button_set_label(btn, "Copied!");
    if (st->copy_reset_timer) g_source_remove(st->copy_reset_timer);
    st->copy_reset_timer = g_timeout_add_seconds(2, on_copy_label_reset, st);
}

void on_toggle_quick_connect_clicked(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (!st->quick_connect_box) return;
    bool vis = gtk_widget_get_visible(st->quick_connect_box);
    gtk_widget_set_visible(st->quick_connect_box, vis ? FALSE : TRUE);
}

void on_card_connect_clicked(GtkButton* btn, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    const char* ip = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-ip"));
    const char* port = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-port"));
    if (!ip) return;
    spawn_client_process(st, ip, port ? port : "47989", "");
}

void on_card_files_clicked(GtkButton* btn, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (st->file_drawer) gtk_widget_set_visible(st->file_drawer, TRUE);
    const char* ip = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-ip"));
    const char* port = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-port"));
    if (ip && (!st->host || !st->host->stats().client_connected)) {
        spawn_client_process(st, ip, port ? port : "47989", "");
    }
}

void on_card_wake_clicked(GtkButton* btn, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    const char* mac = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-mac"));
    const char* name = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "host-name"));
    bool sent = (mac && *mac) ? novadesk::send_wake_on_lan(mac) : false;
    if (sent) {
        gtk_button_set_label(btn, "WoL Sent");
        if (st->client_status_label) {
            std::string msg = std::string("Sent Wake-on-LAN magic packet to ") + (name ? name : mac);
            gtk_label_set_text(GTK_LABEL(st->client_status_label), msg.c_str());
        }
    } else if (st->client_status_label) {
        if (st->quick_connect_box) gtk_widget_set_visible(st->quick_connect_box, TRUE);
        gtk_label_set_text(GTK_LABEL(st->client_status_label),
                           "No saved MAC address yet — connect once on LAN to capture MAC.");
    }
}

void on_close_drawer_clicked(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (st->file_drawer) gtk_widget_set_visible(st->file_drawer, FALSE);
}

void on_open_downloads_clicked(GtkButton*, gpointer) {
    open_path_in_desktop(novadesk::default_downloads_dir());
}

void on_open_transfer_folder_clicked(GtkButton* btn, gpointer) {
    const char* p = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "folder-path"));
    open_path_in_desktop(p ? std::string(p) : novadesk::default_downloads_dir());
}

void send_local_path_if_ready(AppState* st, const std::string& path) {
    if (!st->host || !st->host->is_running() || !st->host->stats().client_connected) {
        if (st->drawer_hint_label) {
            gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Connect a client first to send files.");
        }
        return;
    }
    if (st->host->send_file_to_client(path)) {
        if (st->drawer_hint_label) {
            gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Sending file over E2EE channel...");
        }
    } else if (st->drawer_hint_label) {
        gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Select a regular file to send.");
    }
}

gboolean on_files_dropped(GtkDropTarget*, const GValue* value, double, double, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    gtk_widget_remove_css_class(st->drop_btn, "drop-hover");
    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        auto* fl = static_cast<GdkFileList*>(g_value_get_boxed(value));
        GSList* files = fl ? gdk_file_list_get_files(fl) : nullptr;
        for (GSList* l = files; l != nullptr; l = l->next) {
            char* p = g_file_get_path(G_FILE(l->data));
            if (p) {
                send_local_path_if_ready(st, p);
                g_free(p);
            }
        }
        g_slist_free(files);
        return TRUE;
    }
    return FALSE;
}

GdkDragAction on_drop_enter(GtkDropTarget*, double, double, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->drop_btn) gtk_widget_add_css_class(st->drop_btn, "drop-hover");
    return GDK_ACTION_COPY;
}

void on_drop_leave(GtkDropTarget*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->drop_btn) gtk_widget_remove_css_class(st->drop_btn, "drop-hover");
}

void on_file_dialog_done(GObject* source, GAsyncResult* res, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GtkFileDialog* dlg = GTK_FILE_DIALOG(source);
    GError* err = nullptr;
    GFile* file = gtk_file_dialog_open_finish(dlg, res, &err);
    if (err) g_error_free(err);
    if (file) {
        char* p = g_file_get_path(file);
        if (p) {
            send_local_path_if_ready(st, p);
            g_free(p);
        }
        g_object_unref(file);
    }
}

void on_drop_zone_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Send File to Connected Client");
    gtk_file_dialog_open(dlg, st->main_window, nullptr, on_file_dialog_done, st);
    g_object_unref(dlg);
}

std::string format_bytes(uint64_t b) {
    char buf[32];
    if (b < 1024ULL) std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    else if (b < 1024ULL * 1024ULL) std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1024.0);
    else if (b < 1024ULL * 1024ULL * 1024ULL) std::snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
    else std::snprintf(buf, sizeof(buf), "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

void rebuild_transfers_list(AppState* st, const std::vector<TransferRecord>& list) {
    if (st->nav_transfers_badge) {
        if (list.empty()) {
            gtk_widget_set_visible(st->nav_transfers_badge, FALSE);
        } else {
            gtk_label_set_text(GTK_LABEL(st->nav_transfers_badge), std::to_string(list.size()).c_str());
            gtk_widget_set_visible(st->nav_transfers_badge, TRUE);
        }
    }
    if (!st->transfers_box) return;
    GtkWidget* child = gtk_widget_get_first_child(st->transfers_box);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(st->transfers_box), child);
        child = next;
    }

    if (list.empty()) {
        GtkWidget* empty = gtk_label_new("No recent transfers yet.\nReceived files appear here automatically.");
        gtk_widget_add_css_class(empty, "subtitle");
        gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
        gtk_widget_set_halign(empty, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(st->transfers_box), empty);
        return;
    }

    for (const auto& t : list) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(row, "transfer-row");

        // Top line: filename + right-aligned size/speed
        GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* fname = gtk_label_new(t.filename.c_str());
        gtk_widget_add_css_class(fname, "t-name");
        gtk_label_set_ellipsize(GTK_LABEL(fname), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_hexpand(fname, TRUE);
        gtk_widget_set_halign(fname, GTK_ALIGN_START);
        gtk_widget_set_valign(fname, GTK_ALIGN_CENTER);

        char sp_buf[32];
        if (!t.completed && !t.failed && t.speed_mbps > 0.05) {
            std::snprintf(sp_buf, sizeof(sp_buf), "%.1f MB/s", t.speed_mbps);
        } else {
            std::snprintf(sp_buf, sizeof(sp_buf), "%s", format_bytes(t.total_bytes).c_str());
        }
        GtkWidget* speed = gtk_label_new(sp_buf);
        gtk_widget_add_css_class(speed, "t-speed");
        gtk_widget_set_valign(speed, GTK_ALIGN_CENTER);

        gtk_box_append(GTK_BOX(top), fname);
        gtk_box_append(GTK_BOX(top), speed);
        gtk_box_append(GTK_BOX(row), top);

        // Progress bar (shown prominently when actively transferring)
        double frac = t.completed ? 1.0 : ((t.total_bytes > 0) ? static_cast<double>(t.bytes_done) / static_cast<double>(t.total_bytes) : 0.0);
        frac = std::clamp(frac, 0.0, 1.0);
        if (!t.completed && !t.failed) {
            GtkWidget* pb = gtk_progress_bar_new();
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(pb), frac);
            gtk_box_append(GTK_BOX(row), pb);
        }

        // Bottom status + compact Open button
        GtkWidget* bot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        if (t.failed) {
            GtkWidget* status = gtk_label_new("Transfer failed");
            gtk_widget_add_css_class(status, "t-fail");
            gtk_widget_set_hexpand(status, TRUE);
            gtk_widget_set_halign(status, GTK_ALIGN_START);
            gtk_widget_set_valign(status, GTK_ALIGN_CENTER);
            gtk_box_append(GTK_BOX(bot), status);
        } else if (t.completed) {
            GtkWidget* chk_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            gtk_widget_add_css_class(chk_wrap, "t-check-badge");
            gtk_widget_set_valign(chk_wrap, GTK_ALIGN_CENTER);
            gtk_widget_set_halign(chk_wrap, GTK_ALIGN_CENTER);
            GtkWidget* chk_ico = gtk_image_new_from_icon_name("object-select-symbolic");
            gtk_image_set_pixel_size(GTK_IMAGE(chk_ico), 11);
            gtk_widget_set_halign(chk_ico, GTK_ALIGN_CENTER);
            gtk_widget_set_valign(chk_ico, GTK_ALIGN_CENTER);
            gtk_box_append(GTK_BOX(chk_wrap), chk_ico);

            GtkWidget* status = gtk_label_new("100% Verified");
            gtk_widget_add_css_class(status, "t-ok");
            gtk_widget_set_hexpand(status, TRUE);
            gtk_widget_set_halign(status, GTK_ALIGN_START);
            gtk_widget_set_valign(status, GTK_ALIGN_CENTER);

            GtkWidget* open_btn = gtk_button_new_with_label("Open");
            gtk_widget_add_css_class(open_btn, "t-mini-btn");
            gtk_widget_set_tooltip_text(open_btn, "Open Downloads Folder");
            gtk_widget_set_valign(open_btn, GTK_ALIGN_CENTER);
            g_object_set_data_full(G_OBJECT(open_btn), "folder-path",
                                   g_strdup(t.full_path.c_str()), g_free);
            g_signal_connect(open_btn, "clicked", G_CALLBACK(on_open_transfer_folder_clicked), st);

            gtk_box_append(GTK_BOX(bot), chk_wrap);
            gtk_box_append(GTK_BOX(bot), status);
            gtk_box_append(GTK_BOX(bot), open_btn);
        } else {
            char pbuf[64];
            if (t.speed_mbps > 0.05) {
                std::snprintf(pbuf, sizeof(pbuf), "%.0f%% · %.1f MB/s · SHA-256", frac * 100.0, t.speed_mbps);
            } else {
                std::snprintf(pbuf, sizeof(pbuf), "%.0f%% · SHA-256", frac * 100.0);
            }
            GtkWidget* status = gtk_label_new(pbuf);
            gtk_widget_add_css_class(status, "subtitle");
            gtk_widget_set_hexpand(status, TRUE);
            gtk_widget_set_halign(status, GTK_ALIGN_START);
            gtk_widget_set_valign(status, GTK_ALIGN_CENTER);
            gtk_box_append(GTK_BOX(bot), status);
        }
        gtk_box_append(GTK_BOX(row), bot);
        gtk_box_append(GTK_BOX(st->transfers_box), row);
    }
}

gboolean on_ui_tick(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host && st->host->is_running()) {
        auto hs = st->host->stats();
        if (st->disconnect_btn) {
            gtk_widget_set_sensitive(st->disconnect_btn, hs.client_connected ? TRUE : FALSE);
        }
        if (hs.client_connected) {
            char buf[64];
            if (hs.width > 0 && hs.height > 0) {
                std::snprintf(buf, sizeof(buf), "%ux%u", hs.width, hs.height);
            } else {
                std::snprintf(buf, sizeof(buf), "Active");
            }
            if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), buf);

            std::snprintf(buf, sizeof(buf), "%u FPS", hs.current_fps);
            if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), buf);

            double enc_ms = hs.encode_us / 1000.0;
            std::snprintf(buf, sizeof(buf), "%.1f ms", enc_ms);
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), buf);

            double mbps = (hs.abr_target_kbps > 0 ? hs.abr_target_kbps : hs.bitrate_kbps) / 1000.0;
            std::snprintf(buf, sizeof(buf), "%.1f Mbps", mbps);
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), buf);

            push_spark_sample(st->disp_hist, static_cast<double>(hs.current_fps));
            push_spark_sample(st->enc_hist, enc_ms);
            push_spark_sample(st->bw_hist, mbps);
            if (st->spark_disp) gtk_widget_queue_draw(st->spark_disp);
            if (st->spark_enc) gtk_widget_queue_draw(st->spark_enc);
            if (st->spark_bw) gtk_widget_queue_draw(st->spark_bw);

            std::string cstr = hs.client_addr + (hs.encoder_name.empty() ? "" : (" · " + hs.encoder_name));
            if (hs.zero_copy_active) cstr += " [DMA-BUF]";
            if (hs.packet_loss_permille > 0) {
                char lbuf[32];
                std::snprintf(lbuf, sizeof(lbuf), " · Loss %.1f%%", hs.packet_loss_permille / 10.0);
                cstr += lbuf;
            }
            if (st->conn_client_sub) gtk_label_set_text(GTK_LABEL(st->conn_client_sub), cstr.c_str());
        } else {
            if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Standby");
            if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");
            if (st->conn_client_sub) {
                gtk_label_set_text(GTK_LABEL(st->conn_client_sub), "Waiting for incoming connection...");
            }
        }
    }

    rebuild_trusted_clients_list(st, false);

    if (st->settings_vdisp_label) {
        if (novadesk::detect_linux_display_backend() == novadesk::LinuxDisplayBackend::Wayland) {
            gtk_label_set_text(GTK_LABEL(st->settings_vdisp_label), "Wayland (PipeWire + Portal)");
        } else {
            bool vkms_loaded = std::filesystem::exists("/sys/module/vkms");
            gtk_label_set_text(GTK_LABEL(st->settings_vdisp_label),
                               vkms_loaded ? "VKMS Active (CVT-RBv2 exact)" : "VKMS Helper Ready");
        }
    }

    bool gamepad_perms_now = has_native_gamepad_permissions();
    if (gamepad_perms_now != st->last_gamepad_perms_ready) {
        refresh_gamepad_permission_ui(st);
        if (gamepad_perms_now && st->gamepad_host) {
            st->gamepad_host->upgrade_fallback_slots();
        }
    }

    // Discovered LAN hosts & Device Grid
    std::vector<novadesk::DiscoveredHost> hosts_copy;
    {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        hosts_copy = st->discovered;
        st->disc_dirty = false;
    }
    size_t online_peers = rebuild_devices_grid(st, hosts_copy, false);

    // Local Node Card + Bottom Telemetry Strip + Sidebar Badges
    bool host_live = (st->host && st->host->is_running());
    bool cli_conn = host_live && st->host->stats().client_connected;
    if (st->nav_devices_badge) {
        if (online_peers == 0) {
            gtk_widget_set_visible(st->nav_devices_badge, FALSE);
        } else {
            gtk_label_set_text(GTK_LABEL(st->nav_devices_badge), std::to_string(online_peers).c_str());
            gtk_widget_set_visible(st->nav_devices_badge, TRUE);
        }
    }
    if (st->nav_host_dot) {
        gtk_widget_remove_css_class(st->nav_host_dot, host_live ? "status-dot-idle" : "status-dot-live");
        gtk_widget_add_css_class(st->nav_host_dot, host_live ? "status-dot-live" : "status-dot-idle");
    }
    if (st->local_node_dot) {
        gtk_widget_remove_css_class(st->local_node_dot, host_live ? "status-dot-idle" : "status-dot-live");
        gtk_widget_add_css_class(st->local_node_dot, host_live ? "status-dot-live" : "status-dot-idle");
    }
    if (st->bottom_bar_dot) {
        gtk_widget_remove_css_class(st->bottom_bar_dot, host_live ? "status-dot-idle" : "status-dot-live");
        gtk_widget_add_css_class(st->bottom_bar_dot, host_live ? "status-dot-live" : "status-dot-idle");
    }
    if (st->local_node_title) {
        gtk_label_set_text(GTK_LABEL(st->local_node_title),
                           cli_conn ? "This Linux · Streaming"
                                    : (host_live ? "This Linux · Host Live" : "This Linux · Standby"));
    }
    if (st->bottom_bar_label) {
        if (!st->bottom_bar_flash_msg.empty() &&
            std::chrono::steady_clock::now() < st->bottom_bar_flash_until) {
            gtk_label_set_text(GTK_LABEL(st->bottom_bar_label), st->bottom_bar_flash_msg.c_str());
            gtk_widget_add_css_class(st->bottom_bar_label, "bottom-bar-ok");
        } else {
            if (!st->bottom_bar_flash_msg.empty()) {
                st->bottom_bar_flash_msg.clear();
                gtk_widget_remove_css_class(st->bottom_bar_label, "bottom-bar-ok");
            }
            char bbuf[160];
            const char* eng = st->vk_available ? "Vulkan Video" : "VAAPI / SW";
            if (cli_conn) {
                auto hs = st->host->stats();
                std::snprintf(bbuf, sizeof(bbuf),
                              "%s  ·  Streaming to %s",
                              hs.encoder_name.empty() ? eng : hs.encoder_name.c_str(),
                              hs.client_addr.c_str());
            } else if (host_live) {
                std::snprintf(bbuf, sizeof(bbuf),
                              "%s  ·  LAN Direct Ready (Port %u)",
                              eng, static_cast<unsigned>(st->active_host_port));
            } else {
                std::snprintf(bbuf, sizeof(bbuf),
                              "%s  ·  Host Standby", eng);
            }
            gtk_label_set_text(GTK_LABEL(st->bottom_bar_label), bbuf);
        }
    }
    if (st->bottom_bar_right_label) {
        char rbuf[96];
        if (cli_conn) {
            auto hs = st->host->stats();
            double enc_ms = hs.encode_us / 1000.0;
            double mbps = (hs.abr_target_kbps > 0 ? hs.abr_target_kbps : hs.bitrate_kbps) / 1000.0;
            std::snprintf(rbuf, sizeof(rbuf), "%u FPS · %.1f ms · %.1f Mbps",
                          hs.current_fps, enc_ms, mbps);
        } else {
            std::snprintf(rbuf, sizeof(rbuf), "%zu online · v2.0", online_peers);
        }
        gtk_label_set_text(GTK_LABEL(st->bottom_bar_right_label), rbuf);
    }
    if (st->hub_peers_pill) {
        std::string pt = std::to_string(online_peers) + " online";
        set_status_pill(st->hub_peers_pill, pt.c_str(), online_peers > 0);
    }
    if (st->hub_spark_da) {
        gtk_widget_queue_draw(st->hub_spark_da);
    }
    if (st->hub_telemetry_lbl) {
        if (cli_conn) {
            auto hs = st->host->stats();
            double enc_ms = hs.encode_us / 1000.0;
            double mbps = (hs.abr_target_kbps > 0 ? hs.abr_target_kbps : hs.bitrate_kbps) / 1000.0;
            char tbuf[96];
            std::snprintf(tbuf, sizeof(tbuf), "%u FPS · %.1f ms · %.1f Mbps",
                          hs.current_fps, enc_ms, mbps);
            gtk_label_set_text(GTK_LABEL(st->hub_telemetry_lbl), tbuf);
        } else if (host_live) {
            gtk_label_set_text(GTK_LABEL(st->hub_telemetry_lbl),
                               st->vk_available ? "Standby · Vulkan Ready" : "Standby · VAAPI Ready");
        } else {
            gtk_label_set_text(GTK_LABEL(st->hub_telemetry_lbl), "Host Offline");
        }
    }
    if (st->host_pipe_enc_lbl) {
        if (cli_conn) {
            auto hs = st->host->stats();
            char ebuf[96];
            std::snprintf(ebuf, sizeof(ebuf), "%s · %.1f ms",
                          hs.encoder_name.empty() ? "Vulkan" : hs.encoder_name.c_str(),
                          hs.encode_us / 1000.0);
            gtk_label_set_text(GTK_LABEL(st->host_pipe_enc_lbl), ebuf);
        } else {
            gtk_label_set_text(GTK_LABEL(st->host_pipe_enc_lbl),
                               st->vk_available ? "Vulkan Video · Ready" : "VAAPI / SW · Ready");
        }
    }
    if (st->host_pipe_zc_lbl) {
        if (cli_conn) {
            auto hs = st->host->stats();
            gtk_label_set_text(GTK_LABEL(st->host_pipe_zc_lbl),
                               hs.zero_copy_active ? "0 CPU Copies (Active)" : "Shared Mem Path");
        } else {
            gtk_label_set_text(GTK_LABEL(st->host_pipe_zc_lbl),
                               st->vk_dmabuf ? "0 CPU Copies Ready" : "Standard Transfer");
        }
    }

    // Transfers list
    std::vector<TransferRecord> t_copy;
    bool t_dirty = false;
    {
        std::lock_guard<std::mutex> lk(st->transfers_mu);
        if (st->transfers_dirty) {
            t_copy = st->transfers;
            st->transfers_dirty = false;
            t_dirty = true;
        }
    }
    if (t_dirty) {
        rebuild_transfers_list(st, t_copy);
    }

    return G_SOURCE_CONTINUE;
}

GtkWidget* make_labeled_row(const char* label_txt, GtkWidget* control, GtkWidget** out_lbl = nullptr) {
    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* lbl = gtk_label_new(label_txt);
    gtk_widget_add_css_class(lbl, "field-lbl");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_box_append(GTK_BOX(hbox), lbl);
    gtk_box_append(GTK_BOX(hbox), control);
    if (out_lbl) *out_lbl = lbl;
    return hbox;
}

GtkWidget* make_telemetry_col(const char* title, const char* init_val,
                              std::deque<double>* spark_buf,
                              GtkWidget** out_val_lbl, GtkWidget** out_spark_da) {
    GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(col, "metric-well");

    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* k = gtk_label_new(title);
    gtk_widget_add_css_class(k, "section-k");
    gtk_widget_set_halign(k, GTK_ALIGN_START);
    gtk_widget_set_hexpand(k, TRUE);
    gtk_box_append(GTK_BOX(top), k);

    if (spark_buf) {
        GtkWidget* da = gtk_drawing_area_new();
        gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(da), 42);
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(da), 14);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(da), draw_sparkline, spark_buf, nullptr);
        gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(top), da);
        if (out_spark_da) *out_spark_da = da;
    }

    GtkWidget* v = gtk_label_new(init_val);
    gtk_widget_add_css_class(v, "metric-v");
    gtk_widget_set_halign(v, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(col), top);
    gtk_box_append(GTK_BOX(col), v);
    if (out_val_lbl) *out_val_lbl = v;
    return col;
}

GtkWidget* make_cap_chip(const char* text, const char* css_class) {
    GtkWidget* lbl = gtk_label_new(text);
    gtk_widget_add_css_class(lbl, css_class);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    return lbl;
}

GtkWidget* make_preset_bar(std::array<GtkWidget*, 5>& btns_out, GCallback cb, AppState* st) {
    static constexpr const char* kLabels[5] = {
        "Custom", "Desktop 4:4:4", "Gaming 120", "4K HDR", "WAN Saver"
    };
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_add_css_class(bar, "preset-bar");
    gtk_box_set_homogeneous(GTK_BOX(bar), TRUE);
    for (int i = 0; i < 5; ++i) {
        GtkWidget* b = gtk_button_new_with_label(kLabels[i]);
        gtk_widget_add_css_class(b, "preset-pill");
        if (i == 0) gtk_widget_add_css_class(b, "active");
        g_object_set_data(G_OBJECT(b), "preset-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", cb, st);
        btns_out[i] = b;
        gtk_box_append(GTK_BOX(bar), b);
    }
    return bar;
}

GtkWidget* make_nav_button(const char* label, const char* icon_name, GCallback cb, AppState* st,
                           GtkWidget** out_badge = nullptr, GtkWidget** out_dot = nullptr,
                           const char* btn_class = "top-nav-btn") {
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, btn_class);
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    if (icon_name && icon_name[0]) {
        GtkWidget* ico = gtk_image_new_from_icon_name(icon_name);
        gtk_image_set_pixel_size(GTK_IMAGE(ico), 14);
        gtk_box_append(GTK_BOX(row), ico);
    }
    GtkWidget* lbl = gtk_label_new(label);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), lbl);
    if (out_dot) {
        GtkWidget* d = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(d, "status-dot-idle");
        gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(row), d);
        *out_dot = d;
    }
    if (out_badge) {
        GtkWidget* b = gtk_label_new("0");
        gtk_widget_add_css_class(b, "nav-count-badge");
        gtk_widget_set_visible(b, FALSE);
        gtk_box_append(GTK_BOX(row), b);
        *out_badge = b;
    }
    gtk_button_set_child(GTK_BUTTON(btn), row);
    g_signal_connect(btn, "clicked", cb, st);
    return btn;
}

void send_background_notification() {
    const char* argv[] = {
        "notify-send",
        "-a", "RaguDesk 2.0",
        "RaguDesk 2.0 sigue en segundo plano",
        "Tu sesión remota sigue activa. Haz clic en RD en la barra superior para reabrir la ventana.",
        nullptr
    };
    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        if (err) g_error_free(err);
    }
}

void reset_quit_confirm(AppState* st) {
    if (!st) return;
    if (st->quit_confirm_timer) {
        g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = 0;
    }
    if (st->quit_confirm_box) gtk_widget_set_visible(st->quit_confirm_box, FALSE);
    if (st->quit_btn) gtk_widget_set_visible(st->quit_btn, TRUE);
}

gboolean on_quit_confirm_timeout(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->quit_confirm_timer = 0;
    reset_quit_confirm(st);
    return G_SOURCE_REMOVE;
}

void perform_real_quit(AppState* st) {
    if (!st) return;
    reset_quit_confirm(st);
    st->allow_quit = true;
    if (st->app) g_application_quit(G_APPLICATION(st->app));
}

void on_quit_btn_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    bool client_active = (st->host && st->host->is_running() && st->host->stats().client_connected);
    if (client_active && st->quit_confirm_box && st->quit_btn) {
        gtk_widget_set_visible(st->quit_btn, FALSE);
        gtk_widget_set_visible(st->quit_confirm_box, TRUE);
        if (st->quit_confirm_timer) g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = g_timeout_add_seconds(8, on_quit_confirm_timeout, st);
        return;
    }
    perform_real_quit(st);
}

void on_quit_confirm_yes(GtkButton*, gpointer user_data) {
    perform_real_quit(static_cast<AppState*>(user_data));
}

void on_quit_confirm_cancel(GtkButton*, gpointer user_data) {
    reset_quit_confirm(static_cast<AppState*>(user_data));
}

void on_window_destroy(GtkWidget*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->quit_confirm_timer) {
        g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = 0;
    }
    if (st->copy_reset_timer) {
        g_source_remove(st->copy_reset_timer);
        st->copy_reset_timer = 0;
    }
    st->main_window = nullptr;
    st->stack = nullptr;
    st->nav_hub_btn = nullptr;
    st->nav_devices_btn = nullptr;
    st->nav_devices_badge = nullptr;
    st->nav_host_btn = nullptr;
    st->nav_host_dot = nullptr;
    st->nav_relay_btn = nullptr;
    st->nav_transfers_btn = nullptr;
    st->nav_transfers_badge = nullptr;
    st->nav_settings_btn = nullptr;
    st->file_drawer = nullptr;
    st->host_hub_switch = nullptr;
    st->hub_host_pill = nullptr;
    st->hub_rid_copy_btn = nullptr;
    st->hub_pin_digits.fill(nullptr);
    st->hub_spark_da = nullptr;
    st->hub_telemetry_lbl = nullptr;
    st->hub_apply_btn = nullptr;
    st->hub_preset_btns.fill(nullptr);
    st->hub_peers_pill = nullptr;
    st->host_pipe_enc_lbl = nullptr;
    st->host_pipe_zc_lbl = nullptr;
    st->devices_host_pill = nullptr;
    st->local_node_dot = nullptr;
    st->local_node_title = nullptr;
    st->local_node_sub = nullptr;
    st->bottom_bar_dot = nullptr;
    st->bottom_bar_label = nullptr;
    st->bottom_bar_right_label = nullptr;
    st->quit_btn = nullptr;
    st->quit_confirm_box = nullptr;
    st->host_switch = nullptr;
    st->host_header_switch = nullptr;
    st->host_apply_btn = nullptr;
    st->host_sub_label = nullptr;
    st->host_status_label = nullptr;
    st->ip_label = nullptr;
    st->pin_digits.fill(nullptr);
    st->trusted_label = nullptr;
    st->conn_client_sub = nullptr;
    st->disconnect_btn = nullptr;
    st->metric_res_val = nullptr;
    st->metric_fps_val = nullptr;
    st->metric_enc_val = nullptr;
    st->metric_bw_val = nullptr;
    st->spark_disp = nullptr;
    st->spark_enc = nullptr;
    st->spark_bw = nullptr;
    st->host_disp_dd = nullptr;
    st->host_vdisp_mode_dd = nullptr;
    st->host_res_dd = nullptr;
    st->host_custom_res_box = nullptr;
    st->host_custom_w_entry = nullptr;
    st->host_custom_h_entry = nullptr;
    st->host_preset_btns.fill(nullptr);
    st->host_backend_dd = nullptr;
    st->host_codec_dd = nullptr;
    st->host_fps_dd = nullptr;
    st->host_bitrate_label = nullptr;
    st->host_bitrate_scale = nullptr;
    st->host_chroma_dd = nullptr;
    st->host_hdr_switch = nullptr;
    st->host_rc_dd = nullptr;
    st->host_abr_switch = nullptr;
    st->host_fec_dd = nullptr;
    st->host_audio_switch = nullptr;
    st->host_mute_speakers_switch = nullptr;
    st->host_intra_refresh_switch = nullptr;
    st->host_audio_bitrate_dd = nullptr;
    st->host_tcp_port_entry = nullptr;
    st->host_udp_port_entry = nullptr;
    st->host_hw_probe_label = nullptr;
    st->host_gamepad_status_pill = nullptr;
    st->settings_vdisp_label = nullptr;
    st->settings_vk_label = nullptr;
    st->settings_trusted_label = nullptr;
    st->settings_trusted_list_box = nullptr;
    st->settings_unattended_sw = nullptr;
    st->settings_unattended_label = nullptr;
    st->diag_report_label = nullptr;
    st->diag_copy_btn = nullptr;
    st->perm_input_sw = nullptr;
    st->perm_clip_sw = nullptr;
    st->perm_files_sw = nullptr;
    st->perm_audio_sw = nullptr;
    st->perm_mic_sw = nullptr;
    st->perm_gp_sw = nullptr;
    st->host_uhid_banner = nullptr;
    st->host_uhid_banner_label = nullptr;
    st->host_uhid_enable_btn = nullptr;
    st->settings_uhid_label = nullptr;
    st->settings_uhid_enable_btn = nullptr;
    st->filter_btns.fill(nullptr);
    st->search_entry = nullptr;
    st->quick_connect_box = nullptr;
    st->devices_flowbox = nullptr;
    st->card_spark_states.clear();
    st->client_ip_entry = nullptr;
    st->client_port_entry = nullptr;
    st->client_pin_entry = nullptr;
    st->client_preset_btns.fill(nullptr);
    st->client_codec_dd = nullptr;
    st->client_decoder_dd = nullptr;
    st->client_fps_dd = nullptr;
    st->client_bitrate_label = nullptr;
    st->client_bitrate_scale = nullptr;
    st->client_audio_switch = nullptr;
    st->client_444_sw = nullptr;
    st->client_hdr_sw = nullptr;
    st->client_mic_sw = nullptr;
    st->client_ptt_sw = nullptr;
    st->client_mute_host_sw = nullptr;
    st->client_pacing_dd = nullptr;
    st->client_mouse_sens_label = nullptr;
    st->client_mouse_sens_scale = nullptr;
    st->client_status_label = nullptr;
    st->relay_status_label = nullptr;
    st->relay_transport_label = nullptr;
    st->relay_lan_val = nullptr;
    st->relay_nat_val = nullptr;
    st->relay_wan_val = nullptr;
    st->relay_target_rid_entry = nullptr;
    st->relay_target_pin_entry = nullptr;
    st->relay_server_entry = nullptr;
    st->relay_token_entry = nullptr;
    st->relay_stun_btn = nullptr;
    st->drawer_rid_copy_btn = nullptr;
    st->relay_rid_copy_btn = nullptr;
    st->transfers_box = nullptr;
    st->drop_btn = nullptr;
    st->drawer_hint_label = nullptr;
}

gboolean on_window_close_request(GtkWindow* win, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    bool host_active = (st->host && st->host->is_running()) ||
                       (st->host_switch && gtk_switch_get_active(GTK_SWITCH(st->host_switch)));
    if (!st->allow_quit && host_active) {
        reset_quit_confirm(st);
        gtk_widget_set_visible(GTK_WIDGET(win), FALSE);
        send_background_notification();
        return TRUE;
    }
    return FALSE;
}

GtkWidget* wrap_vertical_scroll(GtkWidget* child) {
    GtkWidget* sc = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_hexpand(sc, TRUE);
    gtk_widget_set_vexpand(sc, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), child);
    return sc;
}

void on_activate(GtkApplication* app, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->app = app;

    // Keep decimal telemetry formatting (ms, MB, Mbps) consistent across system locales
    std::setlocale(LC_NUMERIC, "C");

    if (st->main_window != nullptr) {
        reset_quit_confirm(st);
        gtk_widget_set_visible(GTK_WIDGET(st->main_window), TRUE);
        gtk_window_present(st->main_window);
        return;
    }

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, kObsidianCoralCss);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    gtk_window_set_default_icon_name("ragudesk");
    st->local_host_id = novadesk::load_or_create_host_id();
    st->local_remote_id_str = novadesk::local_remote_id();
    st->opus_compiled = novadesk::OpusAudioEncoder::is_compiled();
    {
        auto vk = novadesk::probe_vulkan_gpu();
        st->vk_available = (vk.vulkan_available && vk.hw_device_index >= 0);
        st->vk_enc_h264 = vk.has_encode_h264;
        st->vk_enc_hevc = vk.has_encode_hevc;
        st->vk_enc_av1 = vk.has_encode_av1;
        st->vk_dmabuf = vk.has_dmabuf_import;
        st->vk_gpu_name = vk.device_name;
        if (st->vk_available) {
            std::string codecs;
            if (vk.has_encode_h264) codecs += "H264";
            if (vk.has_encode_hevc) codecs += (codecs.empty() ? "HEVC" : "+HEVC");
            if (vk.has_encode_av1) codecs += (codecs.empty() ? "AV1" : "+AV1");
            if (codecs.empty()) codecs = "Decode Only";
            st->vk_hw_summary = "Vulkan Video · " + vk.device_name + " (" + codecs +
                                (vk.has_dmabuf_import ? " · DMA-BUF)" : ")");
        } else {
            st->vk_hw_summary = "VAAPI / x264 (" + (vk.detail.empty() ? std::string("no Vulkan HW") : vk.detail) + ")";
        }
    }

    const char* fps_opts[] = {"30 FPS", "60 FPS", "75 FPS", "120 FPS", "144 FPS", nullptr};
    bool is_wayland = (novadesk::detect_linux_display_backend() == novadesk::LinuxDisplayBackend::Wayland);
    bool vk_enc_ready = (st->vk_available && (st->vk_enc_h264 || st->vk_enc_hevc || st->vk_enc_av1));

    GtkWidget* win = gtk_application_window_new(app);
    st->main_window = GTK_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "RaguDesk 2.0");
    gtk_window_set_default_size(GTK_WINDOW(win), 1320, 780);
    g_signal_connect(win, "close-request", G_CALLBACK(on_window_close_request), st);
    g_signal_connect(win, "destroy", G_CALLBACK(on_window_destroy), st);

    GtkWidget* outer_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget* shell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_vexpand(shell, TRUE);

    // ================= 1. TOP UTILITY BAR (52px) =================
    GtkWidget* top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(top_bar, "top-utility-bar");

    GtkWidget* brand_btn = gtk_button_new();
    gtk_widget_add_css_class(brand_btn, "node-card-btn");
    g_signal_connect(brand_btn, "clicked", G_CALLBACK(on_nav_hub), st);

    GtkWidget* brand_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
    GtkWidget* brand_icon = gtk_label_new("RD");
    gtk_widget_add_css_class(brand_icon, "brand-badge");
    gtk_label_set_xalign(GTK_LABEL(brand_icon), 0.5f);
    gtk_label_set_yalign(GTK_LABEL(brand_icon), 0.5f);
    gtk_widget_set_size_request(brand_icon, 34, 34);
    gtk_widget_set_valign(brand_icon, GTK_ALIGN_CENTER);

    GtkWidget* brand_txt_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_valign(brand_txt_col, GTK_ALIGN_CENTER);
    GtkWidget* brand_title_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* brand_nm = gtk_label_new("RaguDesk");
    gtk_widget_add_css_class(brand_nm, "brand-name");
    GtkWidget* ver_tag = gtk_label_new("2.0");
    gtk_widget_add_css_class(ver_tag, "brand-ver");
    gtk_widget_set_valign(ver_tag, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(brand_title_row), brand_nm);
    gtk_box_append(GTK_BOX(brand_title_row), ver_tag);

    GtkWidget* bsub = gtk_label_new("Vulkan · Zero-Copy Engine");
    gtk_widget_add_css_class(bsub, "brand-sub");
    gtk_widget_set_halign(bsub, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(brand_txt_col), brand_title_row);
    gtk_box_append(GTK_BOX(brand_txt_col), bsub);
    gtk_box_append(GTK_BOX(brand_row), brand_icon);
    gtk_box_append(GTK_BOX(brand_row), brand_txt_col);
    gtk_button_set_child(GTK_BUTTON(brand_btn), brand_row);

    GtkWidget* top_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(top_spacer, TRUE);

    st->nav_hub_btn = make_nav_button("Split Hub", "view-dual-symbolic",
                                      G_CALLBACK(on_nav_hub), st, &st->nav_devices_badge);
    gtk_widget_add_css_class(st->nav_hub_btn, "nav-active");
    st->nav_host_btn = make_nav_button("Host Studio", "utilities-terminal-symbolic",
                                       G_CALLBACK(on_nav_host), st, nullptr, &st->nav_host_dot);
    st->nav_relay_btn = make_nav_button("WAN Relay", "network-transmit-receive-symbolic",
                                        G_CALLBACK(on_nav_relay), st);
    st->nav_transfers_btn = make_nav_button("Transfers", "folder-symbolic",
                                            G_CALLBACK(on_nav_transfers), st, &st->nav_transfers_badge);
    st->nav_settings_btn = make_nav_button("Settings", "emblem-system-symbolic",
                                           G_CALLBACK(on_nav_settings), st);

    st->quit_btn = gtk_button_new_from_icon_name("system-shutdown-symbolic");
    gtk_widget_add_css_class(st->quit_btn, "top-quit-btn");
    gtk_widget_set_valign(st->quit_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(st->quit_btn, "Stop Server & Exit");
    g_signal_connect(st->quit_btn, "clicked", G_CALLBACK(on_quit_btn_clicked), st);

    gtk_box_append(GTK_BOX(top_bar), brand_btn);
    gtk_box_append(GTK_BOX(top_bar), top_spacer);
    gtk_box_append(GTK_BOX(top_bar), st->nav_hub_btn);
    gtk_box_append(GTK_BOX(top_bar), st->nav_host_btn);
    gtk_box_append(GTK_BOX(top_bar), st->nav_relay_btn);
    gtk_box_append(GTK_BOX(top_bar), st->nav_transfers_btn);
    gtk_box_append(GTK_BOX(top_bar), st->nav_settings_btn);
    gtk_box_append(GTK_BOX(top_bar), st->quit_btn);

    st->quit_confirm_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(st->quit_confirm_box, "quit-confirm");
    gtk_widget_set_margin_start(st->quit_confirm_box, 16);
    gtk_widget_set_margin_end(st->quit_confirm_box, 16);
    gtk_widget_set_margin_top(st->quit_confirm_box, 6);
    GtkWidget* warn_lbl = gtk_label_new("Active client session detected. Stop Host server & exit completely?");
    gtk_widget_add_css_class(warn_lbl, "quit-warn");
    gtk_widget_set_halign(warn_lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(warn_lbl, TRUE);
    GtkWidget* qc_yes = gtk_button_new_with_label("Quit");
    gtk_widget_add_css_class(qc_yes, "primary-btn");
    g_signal_connect(qc_yes, "clicked", G_CALLBACK(on_quit_confirm_yes), st);
    GtkWidget* qc_no = gtk_button_new_with_label("Cancel");
    gtk_widget_add_css_class(qc_no, "action-btn");
    g_signal_connect(qc_no, "clicked", G_CALLBACK(on_quit_confirm_cancel), st);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), warn_lbl);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), qc_yes);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), qc_no);
    gtk_widget_set_visible(st->quit_confirm_box, FALSE);

    // ================= 2. CENTER WORKSPACE =================
    st->stack = gtk_stack_new();
    gtk_widget_set_hexpand(st->stack, TRUE);
    gtk_widget_set_vexpand(st->stack, TRUE);

    // ---------- DUAL-MODE SPLIT HUB PAGE ("hub": 38% Local Host | 62% Remote Machines) ----------
    GtkWidget* hub_page = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(hub_page, TRUE);
    gtk_widget_set_vexpand(hub_page, TRUE);

    // --- LEFT SPLIT PANE (432px): THIS PC · HOST STUDIO ---
    GtkWidget* hub_left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(hub_left, "host-split-pane");

    auto ips = novadesk::get_local_lan_ips();
    std::string local_ip_only = ips.empty() ? std::string("127.0.0.1") : ips[0];
    std::string hdr_ip_str = st->local_remote_id_str + " · " + local_ip_only;

    GtkWidget* hl_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    GtkWidget* hl_title = gtk_label_new("THIS PC · HOST");
    gtk_widget_add_css_class(hl_title, "hub-section-title");
    gtk_widget_set_halign(hl_title, GTK_ALIGN_START);
    gtk_widget_set_hexpand(hl_title, TRUE);
    gtk_widget_set_valign(hl_title, GTK_ALIGN_CENTER);

    st->hub_apply_btn = gtk_button_new_with_label("Apply");
    gtk_widget_add_css_class(st->hub_apply_btn, "primary-btn");
    gtk_widget_set_visible(st->hub_apply_btn, FALSE);
    g_signal_connect(st->hub_apply_btn, "clicked", G_CALLBACK(on_host_apply_restart_clicked), st);

    st->host_hub_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_hub_switch, "audio-switch");
    gtk_widget_set_valign(st->host_hub_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_hub_switch, "state-set", G_CALLBACK(on_host_switch_state), st);

    st->hub_host_pill = gtk_label_new("● Host Offline");
    gtk_widget_add_css_class(st->hub_host_pill, "pill-idle");
    gtk_widget_set_valign(st->hub_host_pill, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(hl_hdr), hl_title);
    gtk_box_append(GTK_BOX(hl_hdr), st->hub_apply_btn);
    gtk_box_append(GTK_BOX(hl_hdr), st->host_hub_switch);
    gtk_box_append(GTK_BOX(hl_hdr), st->hub_host_pill);
    gtk_box_append(GTK_BOX(hub_left), hl_hdr);

    // Compact Live Host Preview Frame
    GtkWidget* hl_prev_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(hl_prev_wrap, "device-preview-wrap");
    gtk_widget_set_overflow(hl_prev_wrap, GTK_OVERFLOW_HIDDEN);
    GtkWidget* hl_overlay = gtk_overlay_new();
    GtkWidget* hl_prev_da = gtk_drawing_area_new();
    gtk_widget_set_size_request(hl_prev_da, -1, 90);
    auto* hl_ps = new PreviewImageState();
    hl_ps->surface = load_cairo_surface_from_file(resolve_device_asset_path(st->exe_dir, "preview-linux.png"));
    hl_ps->online = true;
    hl_ps->alpha = 0.90;
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(hl_prev_da), draw_preview_surface, hl_ps,
                                   [](gpointer p) { delete static_cast<PreviewImageState*>(p); });
    gtk_overlay_set_child(GTK_OVERLAY(hl_overlay), hl_prev_da);

    GtkWidget* hl_badge_os = gtk_label_new(is_wayland ? "Linux · Wayland" : "Linux · X11");
    gtk_widget_add_css_class(hl_badge_os, "badge-os");
    gtk_widget_set_halign(hl_badge_os, GTK_ALIGN_START);
    gtk_widget_set_valign(hl_badge_os, GTK_ALIGN_START);
    gtk_widget_set_margin_top(hl_badge_os, 7);
    gtk_widget_set_margin_start(hl_badge_os, 7);
    gtk_overlay_add_overlay(GTK_OVERLAY(hl_overlay), hl_badge_os);

    GtkWidget* hl_badge_hw = gtk_label_new(vk_enc_ready ? "Vulkan HW" : "VAAPI / CPU");
    gtk_widget_add_css_class(hl_badge_hw, "badge-lan-inline");
    gtk_widget_set_halign(hl_badge_hw, GTK_ALIGN_END);
    gtk_widget_set_valign(hl_badge_hw, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(hl_badge_hw, 7);
    gtk_widget_set_margin_end(hl_badge_hw, 7);
    gtk_overlay_add_overlay(GTK_OVERLAY(hl_overlay), hl_badge_hw);
    gtk_box_append(GTK_BOX(hl_prev_wrap), hl_overlay);
    gtk_box_append(GTK_BOX(hub_left), hl_prev_wrap);

    // Remote ID + LAN IP Row
    GtkWidget* hl_rid_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(hl_rid_card, "quick-bar-card");
    GtkWidget* hl_rid_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(hl_rid_col, TRUE);
    std::string rid_sub_hdr = "REMOTE ID · " + local_ip_only;
    GtkWidget* hl_rid_k = gtk_label_new(rid_sub_hdr.c_str());
    gtk_widget_add_css_class(hl_rid_k, "section-k");
    gtk_widget_set_halign(hl_rid_k, GTK_ALIGN_START);
    GtkWidget* hl_rid_v = gtk_label_new(st->local_remote_id_str.c_str());
    gtk_widget_add_css_class(hl_rid_v, "remote-id-val");
    gtk_widget_set_halign(hl_rid_v, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(hl_rid_col), hl_rid_k);
    gtk_box_append(GTK_BOX(hl_rid_col), hl_rid_v);

    st->hub_rid_copy_btn = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(st->hub_rid_copy_btn, "action-btn");
    gtk_widget_set_valign(st->hub_rid_copy_btn, GTK_ALIGN_CENTER);
    g_signal_connect(st->hub_rid_copy_btn, "clicked", G_CALLBACK(on_copy_remote_id_clicked), st);
    gtk_box_append(GTK_BOX(hl_rid_card), hl_rid_col);
    gtk_box_append(GTK_BOX(hl_rid_card), st->hub_rid_copy_btn);
    gtk_box_append(GTK_BOX(hub_left), hl_rid_card);

    // Coral ACCESS PIN Card (6 Keycaps + Copy + New PIN)
    GtkWidget* hl_pin_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(hl_pin_card, "pin-hero-card");
    gtk_widget_add_css_class(hl_pin_card, "hub-pin-card");

    GtkWidget* hl_pin_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* hl_pin_k = gtk_label_new("ACCESS PIN");
    gtk_widget_add_css_class(hl_pin_k, "section-k");
    gtk_widget_set_halign(hl_pin_k, GTK_ALIGN_START);
    gtk_widget_set_hexpand(hl_pin_k, TRUE);
    gtk_widget_set_valign(hl_pin_k, GTK_ALIGN_CENTER);

    GtkWidget* hl_pin_copy = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(hl_pin_copy, "action-btn");
    g_signal_connect(hl_pin_copy, "clicked", G_CALLBACK(on_copy_pin_clicked), st);
    GtkWidget* hl_pin_new = gtk_button_new_with_label("New PIN");
    gtk_widget_add_css_class(hl_pin_new, "action-btn");
    g_signal_connect(hl_pin_new, "clicked", G_CALLBACK(on_regen_pin_clicked), st);

    gtk_box_append(GTK_BOX(hl_pin_top), hl_pin_k);
    gtk_box_append(GTK_BOX(hl_pin_top), hl_pin_copy);
    gtk_box_append(GTK_BOX(hl_pin_top), hl_pin_new);
    gtk_box_append(GTK_BOX(hl_pin_card), hl_pin_top);

    GtkWidget* hl_pin_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(hl_pin_row, GTK_ALIGN_CENTER);
    for (size_t i = 0; i < 6; ++i) {
        GtkWidget* d = gtk_label_new("0");
        gtk_widget_add_css_class(d, "hub-pin-keycap");
        gtk_label_set_xalign(GTK_LABEL(d), 0.5f);
        st->hub_pin_digits[i] = d;
        gtk_box_append(GTK_BOX(hl_pin_row), d);
    }
    gtk_box_append(GTK_BOX(hl_pin_card), hl_pin_row);
    gtk_box_append(GTK_BOX(hub_left), hl_pin_card);

    // Compact Live Pipeline + Telemetry Wave Strip
    GtkWidget* hl_wave_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(hl_wave_card, "quick-bar-card");

    std::string short_gpu = st->vk_gpu_name.empty() ? std::string("GPU") : st->vk_gpu_name;
    if (short_gpu.rfind("AMD Radeon ", 0) == 0) short_gpu.erase(0, 11);
    if (short_gpu.rfind("NVIDIA GeForce ", 0) == 0) short_gpu.erase(0, 15);
    size_t paren_pos = short_gpu.find(" (");
    if (paren_pos != std::string::npos) short_gpu.resize(paren_pos);
    if (short_gpu.size() > 16) short_gpu = short_gpu.substr(0, 16);
    std::string pipe_line = std::string(is_wayland ? "PipeWire" : "X11") +
        (st->vk_dmabuf ? " -> DMA-BUF -> " : " -> SHM -> ") + short_gpu +
        (st->opus_compiled ? " -> Opus 48k" : " -> PCM");
    GtkWidget* hl_pipe_lbl = gtk_label_new(pipe_line.c_str());
    gtk_widget_add_css_class(hl_pipe_lbl, "pipeline-pill");
    gtk_label_set_ellipsize(GTK_LABEL(hl_pipe_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(hl_pipe_lbl, GTK_ALIGN_FILL);

    st->hub_spark_da = gtk_drawing_area_new();
    gtk_widget_set_size_request(st->hub_spark_da, -1, 26);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(st->hub_spark_da), draw_hub_telemetry_wave, st, nullptr);

    GtkWidget* hl_wave_foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    st->hub_telemetry_lbl = gtk_label_new("Standby · Vulkan Ready");
    gtk_widget_add_css_class(st->hub_telemetry_lbl, "mono-info");
    gtk_widget_set_halign(st->hub_telemetry_lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->hub_telemetry_lbl, TRUE);
    gtk_widget_set_valign(st->hub_telemetry_lbl, GTK_ALIGN_CENTER);

    GtkWidget* hl_studio_lnk = gtk_button_new_with_label("Studio ->");
    gtk_widget_add_css_class(hl_studio_lnk, "t-mini-btn");
    gtk_widget_set_valign(hl_studio_lnk, GTK_ALIGN_CENTER);
    g_signal_connect(hl_studio_lnk, "clicked", G_CALLBACK(on_nav_host), st);
    gtk_box_append(GTK_BOX(hl_wave_foot), st->hub_telemetry_lbl);
    gtk_box_append(GTK_BOX(hl_wave_foot), hl_studio_lnk);

    gtk_box_append(GTK_BOX(hl_wave_card), hl_pipe_lbl);
    gtk_box_append(GTK_BOX(hl_wave_card), st->hub_spark_da);
    gtk_box_append(GTK_BOX(hl_wave_card), hl_wave_foot);
    gtk_box_append(GTK_BOX(hub_left), hl_wave_card);

    // 2x2 Quick Host Profile Tiles
    struct HubTileDef {
        const char* title;
        const char* sub;
        int preset_idx;
    };
    const HubTileDef hub_tiles[4] = {
        {"Gaming 120",    "120 FPS · 50 Mbps", 2},
        {"Desktop 4:4:4", "Crisp Text · 25M",  1},
        {"4K HDR",        "10-bit P010 · 60M", 3},
        {"WAN Saver",     "HEVC · 10 Mbps",    4},
    };
    GtkWidget* hl_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(hl_grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(hl_grid), 7);
    gtk_grid_set_column_homogeneous(GTK_GRID(hl_grid), TRUE);
    for (int ti = 0; ti < 4; ++ti) {
        GtkWidget* tb = gtk_button_new();
        gtk_widget_add_css_class(tb, "hub-preset-tile");
        GtkWidget* tv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        GtkWidget* tt = gtk_label_new(hub_tiles[ti].title);
        gtk_widget_add_css_class(tt, "card-title");
        gtk_widget_set_halign(tt, GTK_ALIGN_START);
        GtkWidget* ts = gtk_label_new(hub_tiles[ti].sub);
        gtk_widget_add_css_class(ts, "subtitle");
        gtk_widget_set_halign(ts, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(tv), tt);
        gtk_box_append(GTK_BOX(tv), ts);
        gtk_button_set_child(GTK_BUTTON(tb), tv);
        g_object_set_data(G_OBJECT(tb), "preset-idx", GINT_TO_POINTER(hub_tiles[ti].preset_idx));
        g_signal_connect(tb, "clicked", G_CALLBACK(on_hub_preset_tile_clicked), st);
        st->hub_preset_btns[static_cast<size_t>(ti)] = tb;
        gtk_grid_attach(GTK_GRID(hl_grid), tb, ti % 2, ti / 2, 1, 1);
    }
    gtk_box_append(GTK_BOX(hub_left), hl_grid);

    GtkWidget* hub_left_scroll = wrap_vertical_scroll(hub_left);
    gtk_widget_set_size_request(hub_left_scroll, 434, -1);
    gtk_widget_set_hexpand(hub_left_scroll, FALSE);
    gtk_box_append(GTK_BOX(hub_page), hub_left_scroll);

    // --- RIGHT SPLIT PANE (62%): REMOTE MACHINES ---
    GtkWidget* hub_right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(hub_right, "remote-split-pane");
    gtk_widget_set_hexpand(hub_right, TRUE);
    gtk_widget_set_vexpand(hub_right, TRUE);

    GtkWidget* hr_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* hr_title = gtk_label_new("REMOTE MACHINES");
    gtk_widget_add_css_class(hr_title, "hub-section-title");
    gtk_widget_set_valign(hr_title, GTK_ALIGN_CENTER);
    st->hub_peers_pill = gtk_label_new("● 0 online");
    gtk_widget_add_css_class(st->hub_peers_pill, "pill-idle");
    gtk_widget_set_valign(st->hub_peers_pill, GTK_ALIGN_CENTER);

    GtkWidget* hr_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(hr_spacer, TRUE);

    GtkWidget* filter_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(filter_box, "filter-group");
    gtk_widget_set_valign(filter_box, GTK_ALIGN_CENTER);
    const char* filter_names[4] = {"All", "Online", "LAN", "Remote"};
    for (int i = 0; i < 4; ++i) {
        GtkWidget* fb = gtk_button_new_with_label(filter_names[i]);
        gtk_widget_add_css_class(fb, "filter-pill");
        if (i == 0) gtk_widget_add_css_class(fb, "active");
        g_object_set_data(G_OBJECT(fb), "filter-idx", GINT_TO_POINTER(i));
        g_signal_connect(fb, "clicked", G_CALLBACK(on_filter_clicked), st);
        st->filter_btns[i] = fb;
        gtk_box_append(GTK_BOX(filter_box), fb);
    }

    st->search_entry = gtk_entry_new();
    gtk_widget_add_css_class(st->search_entry, "search-entry");
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->search_entry), "Search");
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(st->search_entry), GTK_ENTRY_ICON_PRIMARY, "system-search-symbolic");
    gtk_entry_set_icon_activatable(GTK_ENTRY(st->search_entry), GTK_ENTRY_ICON_PRIMARY, FALSE);
    gtk_widget_set_size_request(st->search_entry, 145, -1);
    gtk_widget_set_valign(st->search_entry, GTK_ALIGN_CENTER);
    g_signal_connect(st->search_entry, "changed", G_CALLBACK(on_search_changed), st);

    GtkWidget* ref_btn = gtk_button_new_with_label("Scan");
    gtk_widget_add_css_class(ref_btn, "action-btn");
    gtk_widget_set_valign(ref_btn, GTK_ALIGN_CENTER);
    g_signal_connect(ref_btn, "clicked", G_CALLBACK(on_refresh_disc_clicked), st);

    gtk_box_append(GTK_BOX(hr_hdr), hr_title);
    gtk_box_append(GTK_BOX(hr_hdr), st->hub_peers_pill);
    gtk_box_append(GTK_BOX(hr_hdr), hr_spacer);
    gtk_box_append(GTK_BOX(hr_hdr), filter_box);
    gtk_box_append(GTK_BOX(hr_hdr), st->search_entry);
    gtk_box_append(GTK_BOX(hr_hdr), ref_btn);
    gtk_box_append(GTK_BOX(hub_right), hr_hdr);

    // 1-Line Instant Quick Connect Bar + Collapsible Client Options Card
    GtkWidget* qc_bar_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(qc_bar_card, "quick-bar-card");

    st->client_ip_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->client_ip_entry), "Host IP or RD-XXXX-XXXX");
    gtk_widget_set_hexpand(st->client_ip_entry, TRUE);

    st->client_port_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->client_port_entry), "47989");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->client_port_entry), 5);
    gtk_widget_set_size_request(st->client_port_entry, 70, -1);

    st->client_pin_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->client_pin_entry), "PIN");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->client_pin_entry), 7);
    gtk_widget_set_size_request(st->client_pin_entry, 96, -1);

    GtkWidget* conn_btn = gtk_button_new_with_label("Connect");
    gtk_widget_add_css_class(conn_btn, "primary-btn");
    g_signal_connect(conn_btn, "clicked", G_CALLBACK(on_connect_clicked), st);

    GtkWidget* qc_opts_btn = gtk_button_new_with_label("Options");
    gtk_widget_add_css_class(qc_opts_btn, "action-btn");
    g_signal_connect(qc_opts_btn, "clicked", G_CALLBACK(on_toggle_quick_connect_clicked), st);

    gtk_box_append(GTK_BOX(qc_bar_card), st->client_ip_entry);
    gtk_box_append(GTK_BOX(qc_bar_card), st->client_port_entry);
    gtk_box_append(GTK_BOX(qc_bar_card), st->client_pin_entry);
    gtk_box_append(GTK_BOX(qc_bar_card), conn_btn);
    gtk_box_append(GTK_BOX(qc_bar_card), qc_opts_btn);
    gtk_box_append(GTK_BOX(hub_right), qc_bar_card);

    // Collapsible Client Stream, Decoder & Audio Options Drawer
    GtkWidget* ccard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(ccard, "card-surface");
    st->quick_connect_box = ccard;

    GtkWidget* cli_preset_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* cpk = gtk_label_new("PROFILE");
    gtk_widget_add_css_class(cpk, "section-k");
    gtk_widget_set_valign(cpk, GTK_ALIGN_CENTER);
    GtkWidget* cli_pbar = make_preset_bar(st->client_preset_btns, G_CALLBACK(on_client_preset_pill_clicked), st);
    gtk_widget_set_hexpand(cli_pbar, TRUE);
    gtk_box_append(GTK_BOX(cli_preset_row), cpk);
    gtk_box_append(GTK_BOX(cli_preset_row), cli_pbar);
    gtk_box_append(GTK_BOX(ccard), cli_preset_row);

    GtkWidget* ccols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_set_homogeneous(GTK_BOX(ccols), TRUE);

    GtkWidget* cleft = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    const char* cli_codecs[] = {"H.264", "HEVC (H.265)", "AV1", nullptr};
    st->client_codec_dd = gtk_drop_down_new_from_strings(cli_codecs);
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Video Codec", st->client_codec_dd));

    const char* cli_decs[] = {"Auto (Vulkan/HW)", "Vulkan Video", "VAAPI", "NVDEC", "Software", nullptr};
    st->client_decoder_dd = gtk_drop_down_new_from_strings(cli_decs);
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Decoder", st->client_decoder_dd));

    st->client_fps_dd = gtk_drop_down_new_from_strings(fps_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(st->client_fps_dd), 1);
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Target FPS", st->client_fps_dd));

    st->client_bitrate_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 2, 150, 1);
    gtk_range_set_value(GTK_RANGE(st->client_bitrate_scale), 15);
    gtk_widget_set_size_request(st->client_bitrate_scale, 125, -1);
    gtk_scale_set_draw_value(GTK_SCALE(st->client_bitrate_scale), FALSE);
    g_signal_connect(st->client_bitrate_scale, "value-changed", G_CALLBACK(on_client_bitrate_changed), st);
    gtk_box_append(GTK_BOX(cleft),
                   make_labeled_row("Bitrate (15 Mbps)", st->client_bitrate_scale, &st->client_bitrate_label));

    const char* pacing_opts[] = {"Min Latency", "Smooth (Adaptive)", nullptr};
    st->client_pacing_dd = gtk_drop_down_new_from_strings(pacing_opts);
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Frame Pacing", st->client_pacing_dd));

    st->client_mouse_sens_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.25, 3.0, 0.05);
    gtk_range_set_value(GTK_RANGE(st->client_mouse_sens_scale), 1.0);
    gtk_widget_set_size_request(st->client_mouse_sens_scale, 125, -1);
    gtk_scale_set_draw_value(GTK_SCALE(st->client_mouse_sens_scale), FALSE);
    g_signal_connect(st->client_mouse_sens_scale, "value-changed", G_CALLBACK(on_client_mouse_sens_changed), st);
    gtk_box_append(GTK_BOX(cleft),
                   make_labeled_row("Mouse Sens (1.00x)", st->client_mouse_sens_scale, &st->client_mouse_sens_label));

    GtkWidget* cright = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    st->client_444_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->client_444_sw, "audio-switch");
    gtk_widget_set_valign(st->client_444_sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Chroma 4:4:4 (Sharp Text)", st->client_444_sw));

    st->client_hdr_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->client_hdr_sw, "audio-switch");
    gtk_widget_set_valign(st->client_hdr_sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("10-bit HDR (P010)", st->client_hdr_sw));

    st->client_audio_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->client_audio_switch, "audio-switch");
    gtk_widget_set_valign(st->client_audio_switch, GTK_ALIGN_CENTER);
    gtk_switch_set_active(GTK_SWITCH(st->client_audio_switch), TRUE);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Receive Audio (Opus)", st->client_audio_switch));

    st->client_mic_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->client_mic_sw, "audio-switch");
    gtk_widget_set_valign(st->client_mic_sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Mic Passthrough", st->client_mic_sw));

    st->client_ptt_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->client_ptt_sw, "audio-switch");
    gtk_widget_set_valign(st->client_ptt_sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Push-to-Talk (Right Alt)", st->client_ptt_sw));

    st->client_mute_host_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->client_mute_host_sw, "audio-switch");
    gtk_widget_set_valign(st->client_mute_host_sw, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Mute Host Speakers", st->client_mute_host_sw));

    gtk_box_append(GTK_BOX(ccols), cleft);
    gtk_box_append(GTK_BOX(ccols), cright);
    gtk_box_append(GTK_BOX(ccard), ccols);

    st->client_status_label = gtk_label_new("Enter IP or Remote ID + 6-digit PIN for first pairing.");
    gtk_widget_add_css_class(st->client_status_label, "subtitle");
    gtk_widget_set_halign(st->client_status_label, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(ccard), st->client_status_label);
    gtk_widget_set_visible(ccard, FALSE);
    gtk_box_append(GTK_BOX(hub_right), ccard);

    // 2-Column Scrolled Remote Device Grid
    GtkWidget* cards_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(cards_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(cards_scroll, TRUE);
    st->devices_flowbox = gtk_flow_box_new();
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 2);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(st->devices_flowbox), 2);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(st->devices_flowbox), 12);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(st->devices_flowbox), 12);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(st->devices_flowbox), TRUE);
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(st->devices_flowbox), GTK_SELECTION_NONE);
    gtk_widget_set_valign(st->devices_flowbox, GTK_ALIGN_START);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(cards_scroll), st->devices_flowbox);
    gtk_box_append(GTK_BOX(hub_right), cards_scroll);
    gtk_box_append(GTK_BOX(hub_page), hub_right);
    gtk_stack_add_named(GTK_STACK(st->stack), hub_page, "hub");

    // ---------- HOST STUDIO PAGE ("host": Visual Pipeline + 2x2 Studio Controls) ----------
    GtkWidget* host_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(host_page, 18);
    gtk_widget_set_margin_bottom(host_page, 16);
    gtk_widget_set_margin_start(host_page, 22);
    gtk_widget_set_margin_end(host_page, 22);

    // Header Row (Title + Live Pill on left; Apply & Restart + Direct Host Switch on right)
    GtkWidget* hp_hdr_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget* hp_left_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_hexpand(hp_left_col, TRUE);
    GtkWidget* hp_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* hp_title = gtk_label_new("Host Studio");
    gtk_widget_add_css_class(hp_title, "page-title");
    st->host_status_label = gtk_label_new("● Offline");
    gtk_widget_add_css_class(st->host_status_label, "pill-idle");
    gtk_widget_set_valign(st->host_status_label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hp_top), hp_title);
    gtk_box_append(GTK_BOX(hp_top), st->host_status_label);

    st->host_sub_label = gtk_label_new(hdr_ip_str.c_str());
    gtk_widget_add_css_class(st->host_sub_label, "mono-info");
    gtk_widget_set_halign(st->host_sub_label, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(hp_left_col), hp_top);
    gtk_box_append(GTK_BOX(hp_left_col), st->host_sub_label);

    GtkWidget* hp_right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(hp_right, GTK_ALIGN_CENTER);
    st->host_apply_btn = gtk_button_new_with_label("Apply & Restart");
    gtk_widget_add_css_class(st->host_apply_btn, "primary-btn");
    gtk_widget_set_valign(st->host_apply_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(st->host_apply_btn, FALSE);
    g_signal_connect(st->host_apply_btn, "clicked", G_CALLBACK(on_host_apply_restart_clicked), st);

    GtkWidget* hp_sw_lbl = gtk_label_new("Host Server");
    gtk_widget_add_css_class(hp_sw_lbl, "field-lbl");
    gtk_widget_set_valign(hp_sw_lbl, GTK_ALIGN_CENTER);
    st->host_header_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_header_switch, "audio-switch");
    gtk_widget_set_valign(st->host_header_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_header_switch, "state-set", G_CALLBACK(on_host_switch_state), st);

    gtk_box_append(GTK_BOX(hp_right), st->host_apply_btn);
    gtk_box_append(GTK_BOX(hp_right), hp_sw_lbl);
    gtk_box_append(GTK_BOX(hp_right), st->host_header_switch);
    gtk_box_append(GTK_BOX(hp_hdr_box), hp_left_col);
    gtk_box_append(GTK_BOX(hp_hdr_box), hp_right);
    gtk_box_append(GTK_BOX(host_page), hp_hdr_box);

    // 4-Stage Visual Pipeline Flow Card
    GtkWidget* pipe_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(pipe_card, "card-surface");
    auto make_stage_box = [](const char* css, const char* k, GtkWidget** out_val, const char* init_v) {
        GtkWidget* b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_add_css_class(b, css);
        gtk_widget_set_hexpand(b, TRUE);
        GtkWidget* kl = gtk_label_new(k);
        gtk_widget_add_css_class(kl, "section-k");
        gtk_widget_set_halign(kl, GTK_ALIGN_START);
        GtkWidget* vl = gtk_label_new(init_v);
        gtk_widget_add_css_class(vl, "mono-info");
        gtk_label_set_ellipsize(GTK_LABEL(vl), PANGO_ELLIPSIZE_END);
        gtk_widget_set_halign(vl, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(b), kl);
        gtk_box_append(GTK_BOX(b), vl);
        if (out_val) *out_val = vl;
        return b;
    };
    auto make_arrow = []() {
        GtkWidget* a = gtk_label_new("->");
        gtk_widget_add_css_class(a, "pipeline-arrow");
        gtk_widget_set_valign(a, GTK_ALIGN_CENTER);
        return a;
    };
    gtk_box_append(GTK_BOX(pipe_card),
                   make_stage_box("pipeline-stage", "CAPTURE", nullptr, is_wayland ? "PipeWire Portal" : "X11 SHM / KMS"));
    gtk_box_append(GTK_BOX(pipe_card), make_arrow());
    gtk_box_append(GTK_BOX(pipe_card),
                   make_stage_box("pipeline-stage", "MEMORY PATH", &st->host_pipe_zc_lbl,
                                  st->vk_dmabuf ? "DMA-BUF Zero-Copy" : "SysRAM Upload"));
    gtk_box_append(GTK_BOX(pipe_card), make_arrow());
    gtk_box_append(GTK_BOX(pipe_card),
                   make_stage_box("pipeline-stage-coral", "GPU ENCODER", &st->host_pipe_enc_lbl,
                                  vk_enc_ready ? "Vulkan Video HW" : "VAAPI / x264"));
    gtk_box_append(GTK_BOX(pipe_card), make_arrow());
    gtk_box_append(GTK_BOX(pipe_card),
                   make_stage_box("pipeline-stage-ok", "TRANSPORT", nullptr,
                                  st->opus_compiled ? "Opus 48k · RS-FEC" : "PCM · RS-FEC"));
    gtk_box_append(GTK_BOX(host_page), pipe_card);

    // Glowing ACCESS PIN Hero Card
    GtkWidget* pin_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 11);
    gtk_widget_add_css_class(pin_card, "pin-hero-card");

    GtkWidget* pin_k = gtk_label_new("ACCESS PIN");
    gtk_widget_add_css_class(pin_k, "section-k");
    gtk_widget_set_halign(pin_k, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(pin_card), pin_k);

    GtkWidget* pin_mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* keycaps_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    std::string init_pin = novadesk::load_or_create_host_pin();
    for (size_t i = 0; i < 6; ++i) {
        GtkWidget* d = gtk_label_new("0");
        gtk_widget_add_css_class(d, "pin-keycap");
        gtk_label_set_xalign(GTK_LABEL(d), 0.5f);
        st->pin_digits[i] = d;
        gtk_box_append(GTK_BOX(keycaps_box), d);
    }
    set_pin_display(st, init_pin);

    GtkWidget* pin_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(pin_spacer, TRUE);

    GtkWidget* copy_btn = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(copy_btn, "action-btn");
    gtk_widget_set_valign(copy_btn, GTK_ALIGN_CENTER);
    g_signal_connect(copy_btn, "clicked", G_CALLBACK(on_copy_pin_clicked), st);

    GtkWidget* regen_btn = gtk_button_new_with_label("New PIN");
    gtk_widget_add_css_class(regen_btn, "action-btn");
    gtk_widget_set_valign(regen_btn, GTK_ALIGN_CENTER);
    g_signal_connect(regen_btn, "clicked", G_CALLBACK(on_regen_pin_clicked), st);

    gtk_box_append(GTK_BOX(pin_mid), keycaps_box);
    gtk_box_append(GTK_BOX(pin_mid), pin_spacer);
    gtk_box_append(GTK_BOX(pin_mid), copy_btn);
    gtk_box_append(GTK_BOX(pin_mid), regen_btn);
    gtk_box_append(GTK_BOX(pin_card), pin_mid);

    gtk_box_append(GTK_BOX(pin_card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    GtkWidget* pin_foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->ip_label = gtk_label_new("Downloads · ~/Downloads/RaguDesk");
    gtk_widget_add_css_class(st->ip_label, "mono-info");
    gtk_widget_set_halign(st->ip_label, GTK_ALIGN_START);
    gtk_widget_set_valign(st->ip_label, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(st->ip_label, TRUE);

    st->trusted_label = gtk_label_new("0 paired devices");
    gtk_widget_add_css_class(st->trusted_label, "subtitle");
    gtk_widget_set_valign(st->trusted_label, GTK_ALIGN_CENTER);
    GtkWidget* rev_btn = gtk_button_new_with_label("Revoke");
    gtk_widget_add_css_class(rev_btn, "action-btn");
    gtk_widget_set_valign(rev_btn, GTK_ALIGN_CENTER);
    g_signal_connect(rev_btn, "clicked", G_CALLBACK(on_revoke_paired_clicked), st);

    gtk_box_append(GTK_BOX(pin_foot), st->ip_label);
    gtk_box_append(GTK_BOX(pin_foot), st->trusted_label);
    gtk_box_append(GTK_BOX(pin_foot), rev_btn);
    gtk_box_append(GTK_BOX(pin_card), pin_foot);
    gtk_box_append(GTK_BOX(host_page), pin_card);

    // Unified Connected Client + 4 Sunken Metric Wells Card
    GtkWidget* client_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 11);
    gtk_widget_add_css_class(client_card, "card-surface");

    GtkWidget* cc_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* cc_left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(cc_left, TRUE);
    GtkWidget* cc_title = gtk_label_new("Connected Client");
    gtk_widget_add_css_class(cc_title, "card-title");
    gtk_widget_set_halign(cc_title, GTK_ALIGN_START);
    st->conn_client_sub = gtk_label_new("Waiting for incoming connection...");
    gtk_widget_add_css_class(st->conn_client_sub, "mono-info");
    gtk_widget_set_halign(st->conn_client_sub, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(cc_left), cc_title);
    gtk_box_append(GTK_BOX(cc_left), st->conn_client_sub);

    st->disconnect_btn = gtk_button_new_with_label("Disconnect");
    gtk_widget_add_css_class(st->disconnect_btn, "action-btn");
    gtk_widget_set_valign(st->disconnect_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_sensitive(st->disconnect_btn, FALSE);
    g_signal_connect(st->disconnect_btn, "clicked", G_CALLBACK(on_disconnect_client_clicked), st);

    gtk_box_append(GTK_BOX(cc_top), cc_left);
    gtk_box_append(GTK_BOX(cc_top), st->disconnect_btn);
    gtk_box_append(GTK_BOX(client_card), cc_top);

    GtkWidget* tel_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_set_homogeneous(GTK_BOX(tel_row), TRUE);
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("DISPLAY", "Standby", &st->disp_hist, &st->metric_res_val, &st->spark_disp));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("FRAME RATE", "—", nullptr, &st->metric_fps_val, nullptr));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("ENCODE", "—", &st->enc_hist, &st->metric_enc_val, &st->spark_enc));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("BITRATE", "—", &st->bw_hist, &st->metric_bw_val, &st->spark_bw));
    gtk_box_append(GTK_BOX(client_card), tel_row);
    gtk_box_append(GTK_BOX(host_page), client_card);

    // Hardware Pipeline Capability Bar
    GtkWidget* hw_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(hw_bar, "engine-strip");
    GtkWidget* hw_ico = gtk_image_new_from_icon_name("video-display-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(hw_ico), 15);
    gtk_widget_add_css_class(hw_ico, "drawer-hdr-icon");
    std::string hw_gpu_str = st->vk_available ? st->vk_gpu_name : st->vk_hw_summary;
    st->host_hw_probe_label = gtk_label_new(hw_gpu_str.c_str());
    gtk_widget_add_css_class(st->host_hw_probe_label, "mono-info");
    gtk_label_set_ellipsize(GTK_LABEL(st->host_hw_probe_label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(st->host_hw_probe_label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->host_hw_probe_label, TRUE);
    gtk_box_append(GTK_BOX(hw_bar), hw_ico);
    gtk_box_append(GTK_BOX(hw_bar), st->host_hw_probe_label);
    gtk_box_append(GTK_BOX(hw_bar), make_cap_chip("VK H.264", st->vk_enc_h264 ? "cap-chip-ok" : "cap-chip-muted"));
    gtk_box_append(GTK_BOX(hw_bar), make_cap_chip("VK HEVC", st->vk_enc_hevc ? "cap-chip-ok" : "cap-chip-muted"));
    gtk_box_append(GTK_BOX(hw_bar), make_cap_chip(st->vk_enc_av1 ? "VK AV1" : "AV1→HEVC",
                                                   st->vk_enc_av1 ? "cap-chip-ok" : "cap-chip-muted"));
    gtk_box_append(GTK_BOX(hw_bar), make_cap_chip("DMA-BUF", st->vk_dmabuf ? "cap-chip-ok" : "cap-chip-muted"));
    gtk_box_append(GTK_BOX(hw_bar), make_cap_chip("Opus 48k", st->opus_compiled ? "cap-chip-cyan" : "cap-chip-muted"));
    gtk_box_append(GTK_BOX(host_page), hw_bar);

    // Compact 1-Click Native DualSense / Wayland Input Permission Banner (auto-hidden once rw)
    st->host_uhid_banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(st->host_uhid_banner, "uhid-banner");
    GtkWidget* uhid_ico = gtk_image_new_from_icon_name("input-gaming-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(uhid_ico), 16);
    gtk_widget_add_css_class(uhid_ico, "uhid-banner-ico");
    gtk_widget_set_valign(uhid_ico, GTK_ALIGN_CENTER);

    st->host_uhid_banner_label = gtk_label_new(kDefaultUhidBannerText);
    gtk_widget_add_css_class(st->host_uhid_banner_label, "uhid-banner-lbl");
    gtk_label_set_xalign(GTK_LABEL(st->host_uhid_banner_label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(st->host_uhid_banner_label), TRUE);
    gtk_widget_set_hexpand(st->host_uhid_banner_label, TRUE);
    gtk_widget_set_valign(st->host_uhid_banner_label, GTK_ALIGN_CENTER);

    st->host_uhid_enable_btn = gtk_button_new_with_label("Enable");
    gtk_widget_add_css_class(st->host_uhid_enable_btn, "compact-coral-btn");
    gtk_widget_set_valign(st->host_uhid_enable_btn, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_uhid_enable_btn, "clicked", G_CALLBACK(on_enable_dualsense_clicked), st);

    gtk_box_append(GTK_BOX(st->host_uhid_banner), uhid_ico);
    gtk_box_append(GTK_BOX(st->host_uhid_banner), st->host_uhid_banner_label);
    gtk_box_append(GTK_BOX(st->host_uhid_banner), st->host_uhid_enable_btn);
    gtk_box_append(GTK_BOX(host_page), st->host_uhid_banner);

    // One-Click Host Stream Preset Bar
    GtkWidget* host_preset_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* hpk = gtk_label_new("STREAM PRESET");
    gtk_widget_add_css_class(hpk, "section-k");
    gtk_widget_set_valign(hpk, GTK_ALIGN_CENTER);
    GtkWidget* host_pbar = make_preset_bar(st->host_preset_btns, G_CALLBACK(on_host_preset_pill_clicked), st);
    gtk_widget_set_hexpand(host_pbar, TRUE);
    gtk_box_append(GTK_BOX(host_preset_row), hpk);
    gtk_box_append(GTK_BOX(host_preset_row), host_pbar);
    gtk_box_append(GTK_BOX(host_page), host_preset_row);

    // Balanced 2x2 Configuration Cards Grid
    GtkWidget* cfg_row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(cfg_row1), TRUE);

    // Card 1: DISPLAY & CAPTURE
    GtkWidget* disp_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(disp_card, "card-surface");
    GtkWidget* dk = gtk_label_new("DISPLAY & CAPTURE");
    gtk_widget_add_css_class(dk, "section-k");
    gtk_widget_set_halign(dk, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(disp_card), dk);

    const char* vdisp_modes[] = {"Virtual Solo", "Virtual Extend", "Physical Only", nullptr};
    st->host_vdisp_mode_dd = gtk_drop_down_new_from_strings(vdisp_modes);
    g_signal_connect(st->host_vdisp_mode_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Mode", st->host_vdisp_mode_dd));

    const char* host_res_opts[] = {
        "Follow Client (Auto)",
        "1280 × 800 (16:10)",
        "1440 × 900 (16:10)",
        "1600 × 1000 (16:10)",
        "1680 × 1050 (16:10)",
        "1920 × 1080 (Full HD)",
        "1920 × 1200 (WUXGA)",
        "2048 × 1280 (HiDPI 16:10)",
        "2560 × 1440 (QHD)",
        "2560 × 1600 (WQXGA)",
        "2880 × 1800 (Retina 16:10)",
        "3440 × 1440 (Ultrawide)",
        "3840 × 2160 (4K UHD)",
        "Custom (W × H)",
        nullptr
    };
    st->host_res_dd = gtk_drop_down_new_from_strings(host_res_opts);
    g_signal_connect(st->host_res_dd, "notify::selected", G_CALLBACK(on_host_res_changed), st);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Resolution", st->host_res_dd));

    st->host_custom_res_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    st->host_custom_w_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_custom_w_entry), "1920");
    gtk_widget_set_size_request(st->host_custom_w_entry, 66, -1);
    st->host_custom_h_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_custom_h_entry), "1200");
    gtk_widget_set_size_request(st->host_custom_h_entry, 66, -1);
    GtkWidget* x_lbl = gtk_label_new("×");
    gtk_widget_add_css_class(x_lbl, "field-lbl");
    GtkWidget* apply_res_btn = gtk_button_new_with_label("Apply");
    gtk_widget_add_css_class(apply_res_btn, "primary-btn");
    g_signal_connect(apply_res_btn, "clicked", G_CALLBACK(on_host_custom_apply_clicked), st);
    GtkWidget* cr_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(cr_spacer, TRUE);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), cr_spacer);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), st->host_custom_w_entry);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), x_lbl);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), st->host_custom_h_entry);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), apply_res_btn);
    gtk_widget_set_visible(st->host_custom_res_box, FALSE);
    gtk_box_append(GTK_BOX(disp_card), st->host_custom_res_box);

    std::vector<std::string> disp_names;
    std::vector<const char*> disp_ptrs;
    for (const auto& d : st->displays) {
        disp_names.push_back(d.name + " (" + std::to_string(d.width) + "x" + std::to_string(d.height) + ")");
    }
    if (disp_names.empty()) disp_names.push_back("Primary Display");
    for (const auto& s : disp_names) disp_ptrs.push_back(s.c_str());
    disp_ptrs.push_back(nullptr);
    st->host_disp_dd = gtk_drop_down_new_from_strings(disp_ptrs.data());
    g_signal_connect(st->host_disp_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Monitor", st->host_disp_dd));

    st->host_intra_refresh_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_intra_refresh_switch, "audio-switch");
    gtk_widget_set_valign(st->host_intra_refresh_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_intra_refresh_switch, "notify::active", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Rolling Intra-Refresh", st->host_intra_refresh_switch));

    // Card 2: VIDEO ENGINE (v2.0)
    GtkWidget* video_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(video_card, "card-surface");
    GtkWidget* sk = gtk_label_new("VIDEO ENGINE");
    gtk_widget_add_css_class(sk, "section-k");
    gtk_widget_set_halign(sk, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(video_card), sk);

    const char* backend_opts[] = {"Auto (Vulkan → VAAPI)", "Vulkan Video (RADV/ANV)", "VAAPI Hardware", "NVIDIA NVENC", "Software (x264)", nullptr};
    st->host_backend_dd = gtk_drop_down_new_from_strings(backend_opts);
    g_signal_connect(st->host_backend_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(video_card), make_labeled_row("Encoder Backend", st->host_backend_dd));

    const char* host_codecs[] = {"H.264", "HEVC (H.265)", "AV1 (HW/Fallback)", nullptr};
    st->host_codec_dd = gtk_drop_down_new_from_strings(host_codecs);
    g_signal_connect(st->host_codec_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(video_card), make_labeled_row("Video Codec", st->host_codec_dd));

    st->host_fps_dd = gtk_drop_down_new_from_strings(fps_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_fps_dd), 1);
    g_signal_connect(st->host_fps_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(video_card), make_labeled_row("Target FPS", st->host_fps_dd));

    st->host_bitrate_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 2, 150, 1);
    gtk_range_set_value(GTK_RANGE(st->host_bitrate_scale), 15);
    gtk_widget_set_size_request(st->host_bitrate_scale, 130, -1);
    gtk_scale_set_draw_value(GTK_SCALE(st->host_bitrate_scale), FALSE);
    g_signal_connect(st->host_bitrate_scale, "value-changed", G_CALLBACK(on_host_bitrate_changed), st);
    gtk_box_append(GTK_BOX(video_card),
                   make_labeled_row("Bitrate (15 Mbps)", st->host_bitrate_scale, &st->host_bitrate_label));

    const char* rc_opts[] = {"CBR (Low Jitter)", "VBR (Quality)", "CQP (Constant QP)", nullptr};
    st->host_rc_dd = gtk_drop_down_new_from_strings(rc_opts);
    g_signal_connect(st->host_rc_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(video_card), make_labeled_row("Rate Control", st->host_rc_dd));

    gtk_box_append(GTK_BOX(cfg_row1), disp_card);
    gtk_box_append(GTK_BOX(cfg_row1), video_card);
    gtk_box_append(GTK_BOX(host_page), cfg_row1);

    GtkWidget* cfg_row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(cfg_row2), TRUE);

    // Card 3: COLOR & TRANSPORT
    GtkWidget* color_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(color_card, "card-surface");
    GtkWidget* ck = gtk_label_new("COLOR & TRANSPORT");
    gtk_widget_add_css_class(ck, "section-k");
    gtk_widget_set_halign(ck, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(color_card), ck);

    const char* chroma_opts[] = {"YUV 4:2:0 (Fast)", "YUV 4:4:4 (Sharp Text)", nullptr};
    st->host_chroma_dd = gtk_drop_down_new_from_strings(chroma_opts);
    g_signal_connect(st->host_chroma_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(color_card), make_labeled_row("Chroma Format", st->host_chroma_dd));

    st->host_hdr_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_hdr_switch, "audio-switch");
    gtk_widget_set_valign(st->host_hdr_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_hdr_switch, "notify::active", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(color_card), make_labeled_row("10-bit HDR (P010)", st->host_hdr_switch));

    st->host_abr_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_abr_switch, "audio-switch");
    gtk_widget_set_valign(st->host_abr_switch, GTK_ALIGN_CENTER);
    gtk_switch_set_active(GTK_SWITCH(st->host_abr_switch), TRUE);
    g_signal_connect(st->host_abr_switch, "notify::active", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(color_card), make_labeled_row("Adaptive Bitrate (ABR)", st->host_abr_switch));

    const char* fec_opts[] = {"Auto (Adaptive RS)", "Off (Lowest Overhead)", "Strong (WAN Protection)", nullptr};
    st->host_fec_dd = gtk_drop_down_new_from_strings(fec_opts);
    g_signal_connect(st->host_fec_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(color_card), make_labeled_row("Packet FEC", st->host_fec_dd));

    // Card 4: AUDIO & INPUT
    GtkWidget* audio_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(audio_card, "card-surface");
    GtkWidget* ak = gtk_label_new("AUDIO & INPUT");
    gtk_widget_add_css_class(ak, "section-k");
    gtk_widget_set_halign(ak, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(audio_card), ak);

    st->host_audio_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_audio_switch, "audio-switch");
    gtk_widget_set_valign(st->host_audio_switch, GTK_ALIGN_CENTER);
    gtk_switch_set_active(GTK_SWITCH(st->host_audio_switch), TRUE);
    g_signal_connect(st->host_audio_switch, "notify::active", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(audio_card), make_labeled_row("System Audio (Opus)", st->host_audio_switch));

    const char* audio_br_opts[] = {"64 kbps", "96 kbps", "128 kbps", "192 kbps", nullptr};
    st->host_audio_bitrate_dd = gtk_drop_down_new_from_strings(audio_br_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_audio_bitrate_dd), 2);
    g_signal_connect(st->host_audio_bitrate_dd, "notify::selected", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(audio_card), make_labeled_row("Audio Bitrate", st->host_audio_bitrate_dd));

    st->host_mute_speakers_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_mute_speakers_switch, "audio-switch");
    gtk_widget_set_valign(st->host_mute_speakers_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_mute_speakers_switch, "notify::active", G_CALLBACK(on_host_dropdown_dirty), st);
    gtk_box_append(GTK_BOX(audio_card), make_labeled_row("Mute Host Speakers", st->host_mute_speakers_switch));

    st->host_gamepad_status_pill = make_cap_chip("Checking...", "cap-chip-muted");
    gtk_box_append(GTK_BOX(audio_card), make_labeled_row("Gamepad & DualSense", st->host_gamepad_status_pill));

    gtk_box_append(GTK_BOX(cfg_row2), color_card);
    gtk_box_append(GTK_BOX(cfg_row2), audio_card);
    gtk_box_append(GTK_BOX(host_page), cfg_row2);
    gtk_stack_add_named(GTK_STACK(st->stack), wrap_vertical_scroll(host_page), "host");

    // ---------- REMOTE RELAY PAGE (Topology Strip + WAN Relay + ID Connect) ----------
    GtkWidget* relay_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_top(relay_page, 18);
    gtk_widget_set_margin_bottom(relay_page, 16);
    gtk_widget_set_margin_start(relay_page, 22);
    gtk_widget_set_margin_end(relay_page, 22);

    GtkWidget* rp_title = gtk_label_new("Remote Relay");
    gtk_widget_add_css_class(rp_title, "page-title");
    gtk_widget_set_halign(rp_title, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(relay_page), rp_title);

    GtkWidget* rid_hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(rid_hero, "pin-hero-card");
    GtkWidget* rid_k = gtk_label_new("YOUR REMOTE ID");
    gtk_widget_add_css_class(rid_k, "section-k");
    gtk_widget_set_halign(rid_k, GTK_ALIGN_START);
    GtkWidget* rid_mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* rid_val = gtk_label_new(st->local_remote_id_str.c_str());
    gtk_widget_add_css_class(rid_val, "metric-v");
    gtk_widget_set_hexpand(rid_val, TRUE);
    gtk_widget_set_halign(rid_val, GTK_ALIGN_START);
    GtkWidget* rid_copy = gtk_button_new_with_label("Copy ID");
    gtk_widget_add_css_class(rid_copy, "primary-btn");
    st->relay_rid_copy_btn = rid_copy;
    g_signal_connect(rid_copy, "clicked", G_CALLBACK(on_copy_remote_id_clicked), st);
    gtk_box_append(GTK_BOX(rid_mid), rid_val);
    gtk_box_append(GTK_BOX(rid_mid), rid_copy);
    st->relay_status_label = gtk_label_new("Zero-Knowledge X25519 + ChaCha20 LAN Direct & WAN Relay ready.");
    gtk_widget_add_css_class(st->relay_status_label, "subtitle");
    gtk_widget_set_halign(st->relay_status_label, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(rid_hero), rid_k);
    gtk_box_append(GTK_BOX(rid_hero), rid_mid);
    gtk_box_append(GTK_BOX(rid_hero), st->relay_status_label);
    gtk_box_append(GTK_BOX(relay_page), rid_hero);

    // 3-Column Connection Topology Strip
    GtkWidget* topo_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(topo_row), TRUE);
    auto make_topo_card = [](const char* kicker, const char* init_val, const char* val_class, GtkWidget** out_lbl) {
        GtkWidget* c = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_widget_add_css_class(c, "topo-card");
        GtkWidget* k = gtk_label_new(kicker);
        gtk_widget_add_css_class(k, "section-k");
        gtk_widget_set_halign(k, GTK_ALIGN_START);
        GtkWidget* v = gtk_label_new(init_val);
        gtk_widget_add_css_class(v, val_class);
        gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_END);
        gtk_widget_set_halign(v, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(c), k);
        gtk_box_append(GTK_BOX(c), v);
        if (out_lbl) *out_lbl = v;
        return c;
    };
    gtk_box_append(GTK_BOX(topo_row),
                   make_topo_card("1 · LAN DIRECT", "UDP Port 47989 · Ready", "rtt-emerald", &st->relay_lan_val));
    gtk_box_append(GTK_BOX(topo_row),
                   make_topo_card("2 · STUN NAT P2P", "RFC 5389 Ready", "rtt-cyan", &st->relay_nat_val));
    gtk_box_append(GTK_BOX(topo_row),
                   make_topo_card("3 · WAN RELAY", "Optional Self-Host", "mono-info", &st->relay_wan_val));
    gtk_box_append(GTK_BOX(relay_page), topo_row);

    GtkWidget* nat_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(nat_card, "card-surface");
    GtkWidget* nat_k = gtk_label_new("NETWORK, STUN & WAN RELAY");
    gtk_widget_add_css_class(nat_k, "section-k");
    gtk_widget_set_halign(nat_k, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(nat_card), nat_k);
    st->relay_transport_label = gtk_label_new("LAN Direct UDP · Active (Port 47989 / Discovery 47988)");
    gtk_widget_add_css_class(st->relay_transport_label, "mono-info");
    gtk_box_append(GTK_BOX(nat_card), make_labeled_row("Direct Transport", st->relay_transport_label));
    GtkWidget* nat2 = gtk_label_new("X25519 Ephemeral + ChaCha20-Poly1305 AEAD (Zero-Knowledge)");
    gtk_widget_add_css_class(nat2, "mono-info");
    gtk_box_append(GTK_BOX(nat_card), make_labeled_row("Encryption", nat2));
    st->relay_server_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->relay_server_entry), "relay.example.com:47998");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->relay_server_entry), 28);
    gtk_widget_set_size_request(st->relay_server_entry, 250, -1);
    g_signal_connect(st->relay_server_entry, "changed", G_CALLBACK(on_relay_endpoint_changed), st);
    gtk_box_append(GTK_BOX(nat_card), make_labeled_row("WAN Relay Endpoint", st->relay_server_entry));

    st->relay_token_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->relay_token_entry), "Optional secret --token");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->relay_token_entry), 28);
    gtk_widget_set_size_request(st->relay_token_entry, 250, -1);
    gtk_box_append(GTK_BOX(nat_card), make_labeled_row("Relay Auth Token", st->relay_token_entry));

    st->relay_stun_btn = gtk_button_new_with_label("Test STUN NAT");
    gtk_widget_add_css_class(st->relay_stun_btn, "action-btn");
    g_signal_connect(st->relay_stun_btn, "clicked", G_CALLBACK(on_test_stun_clicked), st);
    gtk_box_append(GTK_BOX(nat_card), make_labeled_row("NAT Discovery (RFC 5389)", st->relay_stun_btn));

    gtk_box_append(GTK_BOX(nat_card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    GtkWidget* rid_conn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    st->relay_target_rid_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->relay_target_rid_entry), "Remote ID (RD-XXXX-XXXX)");
    gtk_widget_set_hexpand(st->relay_target_rid_entry, TRUE);
    st->relay_target_pin_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->relay_target_pin_entry), "6-digit PIN");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->relay_target_pin_entry), 10);
    gtk_widget_set_size_request(st->relay_target_pin_entry, 112, -1);
    GtkWidget* rid_conn_btn = gtk_button_new_with_label("Connect Remote ID");
    gtk_widget_add_css_class(rid_conn_btn, "primary-btn");
    g_signal_connect(rid_conn_btn, "clicked", G_CALLBACK(on_relay_connect_rid_clicked), st);
    gtk_box_append(GTK_BOX(rid_conn_row), st->relay_target_rid_entry);
    gtk_box_append(GTK_BOX(rid_conn_row), st->relay_target_pin_entry);
    gtk_box_append(GTK_BOX(rid_conn_row), rid_conn_btn);
    gtk_box_append(GTK_BOX(nat_card), rid_conn_row);

    gtk_box_append(GTK_BOX(relay_page), nat_card);
    gtk_stack_add_named(GTK_STACK(st->stack), wrap_vertical_scroll(relay_page), "relay");

    // ---------- SETTINGS PAGE (Two-Column Architecture + Diagnostics Terminal) ----------
    GtkWidget* set_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(set_page, 18);
    gtk_widget_set_margin_bottom(set_page, 16);
    gtk_widget_set_margin_start(set_page, 22);
    gtk_widget_set_margin_end(set_page, 22);

    GtkWidget* sp_title = gtk_label_new("Settings");
    gtk_widget_add_css_class(sp_title, "page-title");
    gtk_widget_set_halign(sp_title, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(set_page), sp_title);

    // Row 1: SERVICE & AUTOSTART | DEVICE IDENTITY & HARDWARE
    GtkWidget* set_row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(set_row1), TRUE);

    GtkWidget* scard_srv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(scard_srv, "card-surface");
    GtkWidget* sk_hdr = gtk_label_new("SERVICE & AUTOSTART");
    gtk_widget_add_css_class(sk_hdr, "section-k");
    gtk_widget_set_halign(sk_hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(scard_srv), sk_hdr);

    st->host_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_switch, "audio-switch");
    gtk_widget_set_valign(st->host_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_switch, "state-set", G_CALLBACK(on_host_switch_state), st);
    gtk_box_append(GTK_BOX(scard_srv), make_labeled_row("Enable Linux Host Server", st->host_switch));

    bool unatt_en = is_systemd_user_service_enabled();
    GtkWidget* unatt_ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->settings_unattended_label = gtk_label_new(unatt_en ? "Enabled (systemd --user)" : "Disabled");
    gtk_widget_add_css_class(st->settings_unattended_label, "mono-info");
    gtk_widget_set_valign(st->settings_unattended_label, GTK_ALIGN_CENTER);
    st->settings_unattended_sw = gtk_switch_new();
    gtk_widget_add_css_class(st->settings_unattended_sw, "audio-switch");
    gtk_widget_set_valign(st->settings_unattended_sw, GTK_ALIGN_CENTER);
    st->updating_unattended = true;
    gtk_switch_set_active(GTK_SWITCH(st->settings_unattended_sw), unatt_en ? TRUE : FALSE);
    st->updating_unattended = false;
    g_signal_connect(st->settings_unattended_sw, "state-set", G_CALLBACK(on_unattended_switch_state), st);
    gtk_box_append(GTK_BOX(unatt_ctrl), st->settings_unattended_label);
    gtk_box_append(GTK_BOX(unatt_ctrl), st->settings_unattended_sw);
    gtk_box_append(GTK_BOX(scard_srv), make_labeled_row("Autostart on Linux Login", unatt_ctrl));

    GtkWidget* ports_ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    st->host_tcp_port_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_tcp_port_entry), "47989");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->host_tcp_port_entry), 6);
    GtkWidget* slash_lbl = gtk_label_new("/");
    gtk_widget_add_css_class(slash_lbl, "mono-info");
    st->host_udp_port_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_udp_port_entry), "47990");
    gtk_editable_set_width_chars(GTK_EDITABLE(st->host_udp_port_entry), 6);
    gtk_box_append(GTK_BOX(ports_ctrl), st->host_tcp_port_entry);
    gtk_box_append(GTK_BOX(ports_ctrl), slash_lbl);
    gtk_box_append(GTK_BOX(ports_ctrl), st->host_udp_port_entry);
    gtk_box_append(GTK_BOX(scard_srv), make_labeled_row("Host Ports (TCP/UDP)", ports_ctrl));

    GtkWidget* dl_btn = gtk_button_new_with_label("Open ~/Downloads/RaguDesk");
    gtk_widget_add_css_class(dl_btn, "action-btn");
    g_signal_connect(dl_btn, "clicked", G_CALLBACK(on_open_downloads_clicked), st);
    gtk_box_append(GTK_BOX(scard_srv), make_labeled_row("Incoming Files Directory", dl_btn));

    GtkWidget* scard_hw = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(scard_hw, "card-surface");
    GtkWidget* hw_hdr = gtk_label_new("DEVICE IDENTITY & HARDWARE");
    gtk_widget_add_css_class(hw_hdr, "section-k");
    gtk_widget_set_halign(hw_hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(scard_hw), hw_hdr);

    GtkWidget* s_rid = gtk_label_new(st->local_remote_id_str.c_str());
    gtk_widget_add_css_class(s_rid, "mono-info");
    gtk_box_append(GTK_BOX(scard_hw), make_labeled_row("Device Remote ID", s_rid));

    std::string mac_s = novadesk::get_local_primary_mac();
    GtkWidget* s_mac = gtk_label_new(mac_s.empty() ? "Unavailable" : mac_s.c_str());
    gtk_widget_add_css_class(s_mac, "mono-info");
    gtk_box_append(GTK_BOX(scard_hw), make_labeled_row("Wake-on-LAN MAC", s_mac));

    st->settings_vdisp_label = gtk_label_new("Checking VKMS...");
    gtk_widget_add_css_class(st->settings_vdisp_label, "mono-info");
    gtk_box_append(GTK_BOX(scard_hw), make_labeled_row("Virtual Display Backend", st->settings_vdisp_label));

    st->settings_vk_label = gtk_label_new(st->vk_hw_summary.c_str());
    gtk_widget_add_css_class(st->settings_vk_label, "mono-info");
    gtk_label_set_ellipsize(GTK_LABEL(st->settings_vk_label), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(scard_hw), make_labeled_row("GPU Video Pipeline", st->settings_vk_label));

    GtkWidget* uhid_ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->settings_uhid_label = gtk_label_new("Checking...");
    gtk_widget_add_css_class(st->settings_uhid_label, "status-needed");
    gtk_label_set_wrap(GTK_LABEL(st->settings_uhid_label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(st->settings_uhid_label), 28);
    gtk_label_set_xalign(GTK_LABEL(st->settings_uhid_label), 1.0f);
    gtk_widget_set_valign(st->settings_uhid_label, GTK_ALIGN_CENTER);
    st->settings_uhid_enable_btn = gtk_button_new_with_label("Enable DualSense");
    gtk_widget_add_css_class(st->settings_uhid_enable_btn, "compact-coral-btn");
    gtk_widget_set_valign(st->settings_uhid_enable_btn, GTK_ALIGN_CENTER);
    g_signal_connect(st->settings_uhid_enable_btn, "clicked", G_CALLBACK(on_enable_dualsense_clicked), st);
    gtk_box_append(GTK_BOX(uhid_ctrl), st->settings_uhid_label);
    gtk_box_append(GTK_BOX(uhid_ctrl), st->settings_uhid_enable_btn);
    gtk_box_append(GTK_BOX(scard_hw), make_labeled_row("Gamepad & DualSense", uhid_ctrl));

    gtk_box_append(GTK_BOX(set_row1), scard_srv);
    gtk_box_append(GTK_BOX(set_row1), scard_hw);
    gtk_box_append(GTK_BOX(set_page), set_row1);

    // Row 2: CLIENT PERMISSIONS (LIVE RBAC) | TRUSTED PAIRED DEVICES
    GtkWidget* set_row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(set_row2), TRUE);

    GtkWidget* pcard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(pcard, "card-surface");
    GtkWidget* pk_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* pk_hdr = gtk_label_new("CLIENT PERMISSIONS (LIVE RBAC)");
    gtk_widget_add_css_class(pk_hdr, "section-k");
    gtk_widget_set_halign(pk_hdr, GTK_ALIGN_START);
    gtk_widget_set_hexpand(pk_hdr, TRUE);
    GtkWidget* pk_full = gtk_button_new_with_label("Full Access");
    gtk_widget_add_css_class(pk_full, "action-btn");
    g_signal_connect(pk_full, "clicked", G_CALLBACK(on_perm_full_clicked), st);
    GtkWidget* pk_guest = gtk_button_new_with_label("Guest Gamepad");
    gtk_widget_add_css_class(pk_guest, "action-btn");
    g_signal_connect(pk_guest, "clicked", G_CALLBACK(on_perm_guest_clicked), st);
    gtk_box_append(GTK_BOX(pk_row), pk_hdr);
    gtk_box_append(GTK_BOX(pk_row), pk_full);
    gtk_box_append(GTK_BOX(pk_row), pk_guest);
    gtk_box_append(GTK_BOX(pcard), pk_row);

    auto make_perm_sw = [&](const char* title, GtkWidget*& sw_out) {
        sw_out = gtk_switch_new();
        gtk_widget_add_css_class(sw_out, "audio-switch");
        gtk_widget_set_valign(sw_out, GTK_ALIGN_CENTER);
        gtk_switch_set_active(GTK_SWITCH(sw_out), TRUE);
        g_signal_connect(sw_out, "notify::active", G_CALLBACK(on_perm_switch_changed), st);
        gtk_box_append(GTK_BOX(pcard), make_labeled_row(title, sw_out));
    };
    make_perm_sw("Keyboard & Mouse Input", st->perm_input_sw);
    make_perm_sw("Clipboard Sync", st->perm_clip_sw);
    make_perm_sw("File Transfer & Explorer", st->perm_files_sw);
    make_perm_sw("System Audio Stream", st->perm_audio_sw);
    make_perm_sw("Microphone Passthrough", st->perm_mic_sw);
    make_perm_sw("Gamepad & DualSense", st->perm_gp_sw);

    GtkWidget* tcard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(tcard, "card-surface");
    GtkWidget* tk_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* tk_hdr = gtk_label_new("TRUSTED PAIRED DEVICES");
    gtk_widget_add_css_class(tk_hdr, "section-k");
    gtk_widget_set_halign(tk_hdr, GTK_ALIGN_START);
    gtk_widget_set_hexpand(tk_hdr, TRUE);
    st->settings_trusted_label = gtk_label_new("0 paired devices");
    gtk_widget_add_css_class(st->settings_trusted_label, "mono-info");
    gtk_widget_set_valign(st->settings_trusted_label, GTK_ALIGN_CENTER);
    GtkWidget* s_rev = gtk_button_new_with_label("Revoke All");
    gtk_widget_add_css_class(s_rev, "action-btn");
    g_signal_connect(s_rev, "clicked", G_CALLBACK(on_revoke_paired_clicked), st);
    gtk_box_append(GTK_BOX(tk_row), tk_hdr);
    gtk_box_append(GTK_BOX(tk_row), st->settings_trusted_label);
    gtk_box_append(GTK_BOX(tk_row), s_rev);
    gtk_box_append(GTK_BOX(tcard), tk_row);

    st->settings_trusted_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(tcard), st->settings_trusted_list_box);

    gtk_box_append(GTK_BOX(set_row2), pcard);
    gtk_box_append(GTK_BOX(set_row2), tcard);
    gtk_box_append(GTK_BOX(set_page), set_row2);

    // Row 3: HARDWARE & VULKAN DIAGNOSTICS (--probe)
    GtkWidget* dcard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(dcard, "card-surface");
    GtkWidget* dk_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* dk_hdr = gtk_label_new("HARDWARE & VULKAN DIAGNOSTICS (--probe)");
    gtk_widget_add_css_class(dk_hdr, "section-k");
    gtk_widget_set_halign(dk_hdr, GTK_ALIGN_START);
    gtk_widget_set_hexpand(dk_hdr, TRUE);
    GtkWidget* d_probe_btn = gtk_button_new_with_label("Run Probe");
    gtk_widget_add_css_class(d_probe_btn, "action-btn");
    g_signal_connect(d_probe_btn, "clicked", G_CALLBACK(on_run_diag_probe_clicked), st);
    st->diag_copy_btn = gtk_button_new_with_label("Copy Report");
    gtk_widget_add_css_class(st->diag_copy_btn, "primary-btn");
    g_signal_connect(st->diag_copy_btn, "clicked", G_CALLBACK(on_copy_diag_report_clicked), st);
    gtk_box_append(GTK_BOX(dk_row), dk_hdr);
    gtk_box_append(GTK_BOX(dk_row), d_probe_btn);
    gtk_box_append(GTK_BOX(dk_row), st->diag_copy_btn);
    gtk_box_append(GTK_BOX(dcard), dk_row);

    GtkWidget* diag_term = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(diag_term, "diag-terminal");
    st->cached_diag_report = build_diagnostic_probe_report(st, false);
    st->diag_report_label = gtk_label_new(st->cached_diag_report.c_str());
    gtk_widget_add_css_class(st->diag_report_label, "mono-info");
    gtk_label_set_selectable(GTK_LABEL(st->diag_report_label), TRUE);
    gtk_label_set_wrap(GTK_LABEL(st->diag_report_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(st->diag_report_label), 0.0f);
    gtk_box_append(GTK_BOX(diag_term), st->diag_report_label);
    gtk_box_append(GTK_BOX(dcard), diag_term);

    gtk_box_append(GTK_BOX(set_page), dcard);
    gtk_stack_add_named(GTK_STACK(st->stack), wrap_vertical_scroll(set_page), "settings");
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "hub");

    // ================= 3. RIGHT FILE TRANSFERS & REMOTE ID DRAWER (292px) =================
    st->file_drawer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(st->file_drawer, "drawer");
    gtk_widget_set_size_request(st->file_drawer, 292, -1);
    gtk_widget_set_visible(st->file_drawer, FALSE);

    GtkWidget* fd_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    GtkWidget* fd_ico = gtk_image_new_from_icon_name("folder-download-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(fd_ico), 15);
    gtk_widget_add_css_class(fd_ico, "drawer-hdr-icon");
    gtk_widget_set_valign(fd_ico, GTK_ALIGN_CENTER);

    GtkWidget* fd_title = gtk_label_new("File Transfers");
    gtk_widget_add_css_class(fd_title, "drawer-title");
    gtk_widget_set_halign(fd_title, GTK_ALIGN_START);
    gtk_widget_set_valign(fd_title, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(fd_title, TRUE);

    GtkWidget* fd_folder = gtk_button_new_from_icon_name("folder-open-symbolic");
    gtk_widget_add_css_class(fd_folder, "icon-btn");
    gtk_widget_set_tooltip_text(fd_folder, "Open Downloads Folder");
    g_signal_connect(fd_folder, "clicked", G_CALLBACK(on_open_downloads_clicked), st);

    GtkWidget* fd_close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(fd_close, "icon-btn");
    gtk_widget_set_tooltip_text(fd_close, "Hide File Transfers");
    g_signal_connect(fd_close, "clicked", G_CALLBACK(on_close_drawer_clicked), st);

    gtk_box_append(GTK_BOX(fd_hdr), fd_ico);
    gtk_box_append(GTK_BOX(fd_hdr), fd_title);
    gtk_box_append(GTK_BOX(fd_hdr), fd_folder);
    gtk_box_append(GTK_BOX(fd_hdr), fd_close);
    gtk_box_append(GTK_BOX(st->file_drawer), fd_hdr);

    GtkWidget* tr_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tr_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(tr_scroll, TRUE);
    st->transfers_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tr_scroll), st->transfers_box);
    gtk_box_append(GTK_BOX(st->file_drawer), tr_scroll);

    // Tall warm coral-dashed Drop Zone with centered upload icon + subtitle inside
    st->drop_btn = gtk_button_new();
    gtk_widget_add_css_class(st->drop_btn, "drop-zone");
    GtkWidget* drop_inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_set_halign(drop_inner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(drop_inner, GTK_ALIGN_CENTER);
    GtkWidget* drop_ico = gtk_image_new_from_icon_name("document-send-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(drop_ico), 20);
    gtk_widget_add_css_class(drop_ico, "drop-icon");
    GtkWidget* drop_title = gtk_label_new("Drop files here to send");
    gtk_widget_add_css_class(drop_title, "drop-title");
    st->drawer_hint_label = gtk_label_new("E2EE · SHA-256 verified");
    gtk_widget_add_css_class(st->drawer_hint_label, "drop-sub");
    gtk_box_append(GTK_BOX(drop_inner), drop_ico);
    gtk_box_append(GTK_BOX(drop_inner), drop_title);
    gtk_box_append(GTK_BOX(drop_inner), st->drawer_hint_label);
    gtk_button_set_child(GTK_BUTTON(st->drop_btn), drop_inner);
    g_signal_connect(st->drop_btn, "clicked", G_CALLBACK(on_drop_zone_clicked), st);

    GtkDropTarget* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(on_files_dropped), st);
    g_signal_connect(drop, "enter", G_CALLBACK(on_drop_enter), st);
    g_signal_connect(drop, "leave", G_CALLBACK(on_drop_leave), st);
    gtk_widget_add_controller(st->drop_btn, GTK_EVENT_CONTROLLER(drop));
    gtk_box_append(GTK_BOX(st->file_drawer), st->drop_btn);

    // Pinned Your Remote ID Card at bottom of Right Drawer
    GtkWidget* drawer_rid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(drawer_rid, "remote-id-card");
    GtkWidget* drid_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(drid_col, TRUE);
    GtkWidget* drid_k = gtk_label_new("Your Remote ID");
    gtk_widget_add_css_class(drid_k, "subtitle");
    gtk_widget_set_halign(drid_k, GTK_ALIGN_START);
    GtkWidget* drid_v = gtk_label_new(st->local_remote_id_str.c_str());
    gtk_widget_add_css_class(drid_v, "remote-id-val");
    gtk_widget_set_halign(drid_v, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(drid_col), drid_k);
    gtk_box_append(GTK_BOX(drid_col), drid_v);
    GtkWidget* drid_copy = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(drid_copy, "action-btn");
    gtk_widget_set_valign(drid_copy, GTK_ALIGN_CENTER);
    st->drawer_rid_copy_btn = drid_copy;
    g_signal_connect(drid_copy, "clicked", G_CALLBACK(on_copy_remote_id_clicked), st);
    gtk_box_append(GTK_BOX(drawer_rid), drid_col);
    gtk_box_append(GTK_BOX(drawer_rid), drid_copy);
    gtk_box_append(GTK_BOX(st->file_drawer), drawer_rid);

    // ================= 4. BOTTOM FIXED 3-ZONE TELEMETRY STRIP (30px) =================
    GtkWidget* bottom_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(bottom_bar, "bottom-bar");
    gtk_widget_set_size_request(bottom_bar, -1, 30);

    st->bottom_bar_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(st->bottom_bar_dot, "status-dot-idle");
    gtk_widget_set_valign(st->bottom_bar_dot, GTK_ALIGN_CENTER);

    st->bottom_bar_label = gtk_label_new("Vulkan Video · Host Standby");
    gtk_widget_add_css_class(st->bottom_bar_label, "bottom-bar-lbl");
    gtk_widget_set_halign(st->bottom_bar_label, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(st->bottom_bar_label), PANGO_ELLIPSIZE_END);

    GtkWidget* bottom_mid = gtk_label_new("X25519 + ChaCha20 · Opus · RS-FEC");
    gtk_widget_add_css_class(bottom_mid, "bottom-bar-lbl");
    gtk_widget_set_hexpand(bottom_mid, TRUE);
    gtk_widget_set_halign(bottom_mid, GTK_ALIGN_CENTER);

    st->bottom_bar_right_label = gtk_label_new("0 peers · v2.0");
    gtk_widget_add_css_class(st->bottom_bar_right_label, "bottom-bar-lbl");
    gtk_widget_set_halign(st->bottom_bar_right_label, GTK_ALIGN_END);

    gtk_box_append(GTK_BOX(bottom_bar), st->bottom_bar_dot);
    gtk_box_append(GTK_BOX(bottom_bar), st->bottom_bar_label);
    gtk_box_append(GTK_BOX(bottom_bar), bottom_mid);
    gtk_box_append(GTK_BOX(bottom_bar), st->bottom_bar_right_label);

    gtk_box_append(GTK_BOX(shell), st->stack);
    gtk_box_append(GTK_BOX(shell), st->file_drawer);
    gtk_box_append(GTK_BOX(outer_vbox), top_bar);
    gtk_box_append(GTK_BOX(outer_vbox), st->quit_confirm_box);
    gtk_box_append(GTK_BOX(outer_vbox), shell);
    gtk_box_append(GTK_BOX(outer_vbox), bottom_bar);
    gtk_window_set_child(GTK_WINDOW(win), outer_vbox);

    seed_recent_downloads(st);
    refresh_gamepad_permission_ui(st);
    sync_host_switches(st, true);
    start_or_stop_host(st, true);
    st->scanner.start([st](const std::vector<novadesk::DiscoveredHost>& list) {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        st->discovered = list;
        st->disc_dirty = true;
    });

    g_timeout_add(450, on_ui_tick, st);
    on_ui_tick(st);
    gtk_window_present(GTK_WINDOW(win));
}

gboolean on_unix_quit(gpointer user_data) {
    perform_real_quit(static_cast<AppState*>(user_data));
    return G_SOURCE_REMOVE;
}

} // namespace

int main(int argc, char** argv) {
    bool new_instance = false;
    std::vector<char*> gtk_argv;
    gtk_argv.reserve(static_cast<size_t>(argc));
    if (argc > 0) {
        gtk_argv.push_back(argv[0]);
    }
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && std::string(argv[i]) == "--new-instance") {
            new_instance = true;
        } else {
            gtk_argv.push_back(argv[i]);
        }
    }

    AppState state;
    state.exe_dir = get_self_dir();
    {
        auto probe = novadesk::create_linux_host_backend(true);
        if (probe.capture) {
            state.displays = probe.capture->list_displays();
        }
    }
    GApplicationFlags app_flags = new_instance
        ? G_APPLICATION_NON_UNIQUE
        : G_APPLICATION_DEFAULT_FLAGS;
    GtkApplication* app = gtk_application_new("com.ragudesk.app", app_flags);
    state.app = app;
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &state);
    g_unix_signal_add(SIGINT, on_unix_quit, &state);
    g_unix_signal_add(SIGTERM, on_unix_quit, &state);
    int rc = g_application_run(G_APPLICATION(app), static_cast<int>(gtk_argv.size()), gtk_argv.data());
    state.alive->store(false);
    if (state.quit_confirm_timer) {
        g_source_remove(state.quit_confirm_timer);
        state.quit_confirm_timer = 0;
    }
    if (state.copy_reset_timer) {
        g_source_remove(state.copy_reset_timer);
        state.copy_reset_timer = 0;
    }
    state.scanner.stop();
    state.gamepad_host = nullptr;
    if (state.host) state.host->stop();
    g_object_unref(app);
    return rc;
}
