#pragma once

namespace ragudesk::ui {

inline constexpr char kWorkspaceCss[] = R"CSS(
window {
    background: #090E19;
    color: #F1F7FF;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 13px;
}
.drawer {
    background: #0E1626;
    padding: 20px 18px;
    border-left: 1px solid #334863;
    box-shadow: -12px 0 24px rgba(3, 7, 16, 0.42);
}
.brand-name {
    font-size: 20px;
    font-weight: 750;
    color: #F1F7FF;
    letter-spacing: -0.8px;
}
.page-title {
    font-size: 22px;
    font-weight: 700;
    color: #F1F7FF;
    letter-spacing: -0.3px;
}
.drawer-title {
    font-size: 14.5px;
    font-weight: 700;
    color: #F1F7FF;
}
.drawer-hdr-icon {
    color: #A7B8D4;
}
.card-title {
    font-size: 14px;
    font-weight: 700;
    color: #F1F7FF;
}
.section-k {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 0.9px;
    color: #9BADCA;
}
.field-lbl {
    font-size: 12px;
    font-weight: 500;
    color: #A7B8D4;
}
.subtitle {
    color: #9BADCA;
    font-size: 12px;
}
.mono-info {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #A7B8D4;
}
.card-surface {
    background-color: #131F32;
    border: 1px solid #263751;
    border-radius: 13px;
    padding: 13px 15px;
}
.pin-hero-card {
    background: #131F32;
    border: 1px solid #30425D;
    border-radius: 16px;
    padding: 14px 16px;
}
.pin-keycap {
    background-color: #1B2B43;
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
    color: #F1F7FF;
}
.pill-live {
    background-color: #103337;
    border: 1px solid rgba(81, 228, 204, 0.44);
    color: #51E4CC;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
.pill-idle {
    background-color: #18283E;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #A7B8D4;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
button.primary-btn {
    background-image: linear-gradient(115deg, #70F1DC, #43D9C3);
    color: #062628;
    text-shadow: none;
    font-size: 12px;
    font-weight: 700;
    border-radius: 8px;
    padding: 5px 14px;
    min-height: 30px;
    border: none;
    box-shadow: none;
}
button.primary-btn:hover {
    opacity: 0.92;
}
button.action-btn {
    background-color: #1B2B43;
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
    background-color: #263C59;
    border-color: rgba(255, 255, 255, 0.18);
}
button.action-btn:disabled {
    background-color: #132137;
    color: #A7B8D4;
    border-color: rgba(255, 255, 255, 0.12);
    opacity: 0.68;
}
button.card-connect-btn {
    background-image: linear-gradient(115deg, #70F1DC, #43D9C3);
    color: #062628;
    text-shadow: none;
    font-size: 12px;
    font-weight: 700;
    border-radius: 7px;
    padding: 3px 13px;
    min-height: 26px;
    border: none;
    box-shadow: 0 2px 8px rgba(127, 125, 231, 0.22);
}
button.card-connect-btn:hover {
    opacity: 0.92;
}
button.card-files-btn {
    background-color: rgba(164, 154, 255, 0.12);
    background-image: none;
    color: #BEB8FF;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(164, 154, 255, 0.34);
    border-radius: 7px;
    padding: 3px 12px;
    min-height: 26px;
    box-shadow: none;
}
button.card-files-btn:hover {
    background-color: rgba(164, 154, 255, 0.2);
    border-color: rgba(164, 154, 255, 0.52);
    color: #FFFFFF;
}
button.card-wake-btn {
    background-color: #202735;
    background-image: none;
    color: #A8B4C4;
    font-size: 12px;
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
    color: #F1F7FF;
}
button.icon-btn {
    background-color: transparent;
    background-image: none;
    color: #9BADCA;
    border: none;
    border-radius: 7px;
    padding: 4px;
    min-width: 26px;
    min-height: 26px;
    box-shadow: none;
}
button.icon-btn:hover {
    background-color: #18283E;
    color: #F1F7FF;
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
    background-color: #1B2B43;
    background-image: none;
    color: #F1F7FF;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 10px;
    min-height: 28px;
    font-size: 12px;
    box-shadow: none;
}
dropdown > button:hover {
    background-color: #263C59;
    border-color: rgba(255, 255, 255, 0.18);
}
popover > contents {
    background-color: #101C2F;
    color: #F1F7FF;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 10px;
}
popover listview row:selected {
    background-color: #232D3F;
    color: #F1F7FF;
}
entry {
    background-color: #0A1221;
    color: #F1F7FF;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 9px;
    min-height: 28px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
}
entry:focus-within {
    border-color: #51E4CC;
}
switch {
    background-color: #243652;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 999px;
    min-width: 40px;
    min-height: 22px;
}
switch:checked {
    background: #51E4CC;
    border-color: #51E4CC;
}
switch.audio-switch:checked {
    background-color: #51E4CC;
    border-color: #51E4CC;
}
switch > slider {
    background-color: #FFFFFF;
    border-radius: 999px;
    min-width: 16px;
    min-height: 16px;
    margin: 2px;
}
scale trough {
    background-color: #243652;
    border: none;
    border-radius: 999px;
    min-height: 5px;
}
scale highlight {
    background-image: linear-gradient(90deg, #A49AFF, #51E4CC);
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
    background-color: #131F32;
    border: 1px solid #263751;
    border-radius: 10px;
    padding: 9px 11px;
}
.t-name {
    font-size: 12px;
    font-weight: 600;
    color: #F1F7FF;
}
.t-speed {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #9BADCA;
}
.t-check-badge {
    background-color: #51E4CC;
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
    background-color: #1B2B43;
    background-image: none;
    color: #CBD5E1;
    font-size: 11px;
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
    background-color: #233551;
    border-radius: 999px;
    min-height: 4px;
}
progressbar progress {
    background-color: #51E4CC;
    border-radius: 999px;
    min-height: 4px;
}
button.drop-zone {
    background-color: rgba(81, 228, 204, 0.05);
    background-image: none;
    color: #CBD5E1;
    border: 1.5px dashed rgba(164, 154, 255, 0.54);
    border-radius: 11px;
    min-height: 92px;
    padding: 14px 12px;
    box-shadow: none;
}
button.drop-zone:hover,
button.drop-zone.drop-hover {
    background-color: rgba(164, 154, 255, 0.12);
    border-color: #51E4CC;
    color: #FFFFFF;
}
.drop-icon {
    color: #A7B8D4;
}
.drop-title {
    font-size: 12px;
    font-weight: 500;
    color: #CBD5E1;
}
.drop-sub {
    font-size: 10px;
    color: #849AB9;
}
list {
    background-color: #101C2F;
    border: 1px solid #263751;
    border-radius: 10px;
}
list > row {
    padding: 9px 12px;
    border-bottom: 1px solid rgba(255, 255, 255, 0.06);
    color: #F1F7FF;
}
list > row:hover {
    background-color: #1E2738;
}
list > row:selected {
    background-color: #253044;
    color: #FFFFFF;
}
separator {
    background-color: #263751;
}
flowboxchild {
    padding: 0;
    margin: 0;
    background: transparent;
    border: none;
    outline: none;
}
.device-card {
    background-color: #131F32;
    border: 1px solid #263751;
    border-radius: 13px;
    padding: 14px;
}
.device-card:hover {
    border-color: rgba(164, 154, 255, 0.48);
    box-shadow: 0 6px 20px rgba(0, 0, 0, 0.30);
}
.device-preview-wrap {
    background-color: #0A1221;
    border: 1px solid rgba(255, 255, 255, 0.07);
    border-radius: 10px;
}
.badge-os {
    background-color: rgba(11, 15, 23, 0.86);
    border: 1px solid rgba(255, 255, 255, 0.14);
    color: #F1F7FF;
    border-radius: 7px;
    padding: 3px 9px 3px 6px;
    font-size: 11px;
    font-weight: 700;
}
.filter-group {
    background-color: #101B2D;
    border: 1px solid #263751;
    border-radius: 9px;
    padding: 2px;
}
button.filter-pill {
    background-color: transparent;
    background-image: none;
    color: #A7B8D4;
    border: 1px solid transparent;
    border-radius: 7px;
    padding: 2px 10px;
    min-height: 26px;
    font-size: 12px;
    font-weight: 600;
    box-shadow: none;
}
button.filter-pill:hover {
    background-color: rgba(255, 255, 255, 0.04);
    color: #F1F7FF;
}
button.filter-pill.active {
    background: #2A3052;
    color: #D0C9FF;
    border-color: #444872;
}
entry.search-entry {
    background-color: #0D1829;
    border: 1px solid rgba(255, 255, 255, 0.09);
    border-radius: 8px;
    min-height: 32px;
    padding: 0 9px;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 12px;
}
entry.search-entry > image.left {
    color: #849AB9;
    margin-right: 4px;
}
.card-id-lbl {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #849AB9;
}
.rtt-emerald {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 12px;
    font-weight: 700;
    color: #51E4CC;
}
.rtt-cyan {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 12px;
    font-weight: 700;
    color: #38BDF8;
}
.nav-count-badge {
    background-color: #243652;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #E2E8F0;
    border-radius: 6px;
    padding: 1px 6px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 700;
}
.remote-id-card {
    background-color: #131F32;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 11px;
    padding: 10px 12px;
}
.remote-id-val {
    font: bold 18px "JetBrains Mono", monospace;
    color: #75EFDE;
    letter-spacing: 0.7px;
}
.bottom-bar {
    background-color: #0B1220;
    border-top: 1px solid #263751;
    padding: 5px 16px;
    min-height: 30px;
}
.bottom-bar-lbl {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #9BADCA;
}
.bottom-bar-lbl.bottom-bar-ok {
    color: #51E4CC;
}
.status-dot-live {
    background-color: #51E4CC;
    border-radius: 999px;
    min-width: 8px;
    min-height: 8px;
    box-shadow: 0 0 8px rgba(81, 228, 204, 0.70);
}
.status-dot-idle {
    background-color: #849AB9;
    border-radius: 999px;
    min-width: 8px;
    min-height: 8px;
}
.uhid-banner {
    background-color: rgba(245, 158, 11, 0.08);
    background-image: linear-gradient(90deg, rgba(245, 158, 11, 0.09) 0%, rgba(127, 125, 231, 0.07) 100%);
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
    font-size: 12px;
    font-weight: 600;
    color: #51E4CC;
}
.status-needed {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 12px;
    font-weight: 600;
    color: #F59E0B;
}
button.compact-primary-btn {
    background-image: linear-gradient(115deg, #70F1DC, #43D9C3);
    color: #062628;
    text-shadow: none;
    font-size: 12px;
    font-weight: 700;
    border-radius: 7px;
    padding: 3px 13px;
    min-height: 26px;
    border: none;
    box-shadow: none;
}
button.compact-primary-btn:hover {
    opacity: 0.92;
}
button.compact-primary-btn:disabled {
    opacity: 0.58;
}
.engine-strip {
    background-color: #131F32;
    border: 1px solid #263751;
    border-radius: 11px;
    padding: 9px 13px;
}
.cap-chip-ok {
    background-color: #103337;
    border: 1px solid rgba(81, 228, 204, 0.38);
    color: #51E4CC;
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
.cap-chip-muted {
    background-color: #1C2331;
    border: 1px solid rgba(255, 255, 255, 0.09);
    color: #A7B8D4;
    border-radius: 999px;
    padding: 2px 8px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 600;
}
.metric-well {
    background-color: #0E1626;
    border: 1px solid rgba(255, 255, 255, 0.07);
    border-radius: 10px;
    padding: 9px 11px;
}
.preset-bar {
    background-color: #0E1626;
    border: 1px solid #263751;
    border-radius: 10px;
    padding: 3px;
}
button.preset-pill {
    background-color: transparent;
    background-image: none;
    color: #A7B8D4;
    border: 1px solid transparent;
    border-radius: 7px;
    padding: 4px 10px;
    min-height: 27px;
    font-size: 12px;
    font-weight: 600;
    box-shadow: none;
}
button.preset-pill:hover {
    background-color: #18202E;
    color: #F1F7FF;
}
button.preset-pill.active {
    background-image: linear-gradient(180deg, rgba(164, 154, 255, 0.20) 0%, rgba(127, 125, 231, 0.10) 100%);
    background-color: rgba(164, 154, 255, 0.14);
    border: 1px solid rgba(164, 154, 255, 0.46);
    color: #FFFFFF;
}
.diag-terminal {
    background-color: #0A1221;
    border: 1px solid #263751;
    border-radius: 10px;
    padding: 11px 13px;
}
.topo-card {
    background-color: #131F32;
    border: 1px solid #263751;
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
expander > title {
    color: #A7B8D4;
    font-size: 12px;
    font-weight: 600;
    padding: 4px 2px;
}
.top-utility-bar {
    background: #0C1423;
    border-bottom: 1px solid #23334B;
    padding: 12px 22px;
}
button.top-nav-btn {
    background: transparent;
    color: #A9BBD4;
    font-size: 13px;
    font-weight: 600;
    border: 1px solid transparent;
    border-radius: 10px;
    padding: 6px 12px;
    min-height: 27px;
    box-shadow: none;
}
button.top-nav-btn:hover {
    background-color: #232D40;
    color: #FFFFFF;
}
button.top-nav-btn.nav-active {
    background: #123337;
    color: #68EDDA;
    border-color: #235355;
}
button.top-quit-btn {
    background: #121F32;
    border: 1px solid #293B54;
    color: #A9BBD4;
    border-radius: 10px;
    padding: 4px;
    min-width: 30px;
    min-height: 30px;
    box-shadow: none;
}
button.top-quit-btn:hover {
    background-color: #EE524D;
    border-color: #EE524D;
    color: #FFFFFF;
}
.host-split-pane {
    background: #0E1626;
    border-right: 1px solid #23334B;
    padding: 20px 22px;
}
.remote-split-pane {
    padding: 22px 28px;
}
.hub-section-title {
    font-size: 21px;
    font-weight: 700;
    letter-spacing: -0.6px;
    color: #F1F7FF;
}
.hub-pin-card {
    padding: 0;
}
.hub-pin-keycap {
    background: #0B1525;
    border: 1px solid #30425D;
    border-radius: 9px;
    min-height: 43px;
    font: bold 21px "JetBrains Mono", monospace;
    color: #E1E8FF;
}
button.hub-preset-tile {
    background: #142137;
    border: 1px solid #263751;
    border-radius: 12px;
    padding: 10px 11px;
    box-shadow: none;
}
button.hub-preset-tile:hover {
    background-color: #1E304E;
    border-color: rgba(255, 255, 255, 0.18);
}
button.hub-preset-tile.active {
    background: #252846;
    border-color: #918AE8;
}
.pipeline-pill {
    color: #A9BBD4;
    font: 11px "JetBrains Mono", monospace;
}
.quick-bar-card {
    background: #131F32;
    border: 1px solid #263751;
    border-radius: 14px;
    padding: 12px 14px;
}
.pipeline-stage {
    background-color: #131F32;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-stage-iris {
    background-color: rgba(164, 154, 255, 0.08);
    border: 1px solid rgba(164, 154, 255, 0.50);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-stage-ok {
    background-color: rgba(81, 228, 204, 0.07);
    border: 1px solid rgba(81, 228, 204, 0.42);
    border-radius: 10px;
    padding: 9px 11px;
}
.pipeline-arrow {
    color: #38BDF8;
    font-size: 15px;
    font-weight: 800;
}
.badge-lan-inline {
    background-color: #103337;
    border: 1px solid rgba(81, 228, 204, 0.42);
    color: #51E4CC;
    border-radius: 999px;
    padding: 2px 9px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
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
    font-size: 11px;
    font-weight: 700;
}
.badge-offline-inline {
    background-color: #16263C;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #A7B8D4;
    border-radius: 999px;
    padding: 2px 9px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 11px;
    font-weight: 600;
}

button:focus-visible, entry:focus-within { outline: 2px solid #A49AFF; outline-offset: 2px; }
button { text-shadow: none; }
switch:checked > slider { background: #0C2D30; }
.quick-connect {
    background: linear-gradient(110deg, #14243A, #141F34 68%, #1C2140);
    border: 1px solid #304663;
    border-radius: 17px;
    padding: 18px 20px 16px;
}
.quick-connect entry { font-size: 14px; min-height: 35px; border-color: #344962; padding: 4px 12px; }
.quick-connect .primary-btn { min-height: 35px; font-size: 14px; padding: 5px 25px; border-radius: 10px; }
.quick-connect .subtitle { color: #ABBDD5; }
.quick-connect .action-btn { background: #252D4B; border-color: #3F4968; color: #CDC9FF; }
.quick-connect .action-btn:hover { background: #343D5D; }
.connect-title { color: #F1F7FF; font-size: 24px; font-weight: 750; letter-spacing: -0.7px; }
.device-empty { background: #0D1728; border: 1px dashed #30445F; border-radius: 18px; padding: 40px 16px 46px; }
.empty-title { font-size: 18px; font-weight: 650; color: #ECF3FF; letter-spacing: -0.4px; }
.device-empty .subtitle { font-size: 13px; }
.device-card .card-title { font-size: 16px; }
.host-cover { border-radius: 15px 15px 0 0; border: 0; }
.access-fields { padding: 12px 16px 16px; }
.hub-pin-card .action-btn { padding: 3px 11px; min-height: 23px; }
.hub-pin-card .section-k, .host-split-pane .section-k { font-size: 11px; color: #A9BBD4; }
.hub-preset-tile image { color: #B4ACFF; }
.hub-preset-tile .card-title { font-size: 13px; }
.hub-preset-tile .subtitle { font-size: 11px; }
.hub-preset-tile.active .card-title { color: #CBC6FF; }
)CSS";

} // namespace ragudesk::ui
