# RaguDesk v2.0 Self-Hosted Zero-Knowledge WAN Relay & STUN (`ragudesk-relay`)

`ragudesk-relay` coordinates NAT hole-punching (including an **embedded RFC 5389 STUN reflector** on its UDP port `47999`) and falls back automatically to blind E2EE TCP/UDP forwarding when either peer sits behind a Symmetric NAT or CGNAT. You connect using only a Remote ID (`RD-XXXX-XXXX`) and optional shared token (`--token`), without exposing LAN IPs or opening router ports.

## Security Model (Zero-Knowledge E2EE)
- All video, audio, mic, input, file transfers, and DualSense USB/IP traffic remain **X25519 + ChaCha20-Poly1305 encrypted** end-to-end between Host and Client.
- `ragudesk-relay` only routes framed TCP bridge streams (`RDRL`) and 12-byte wrapped UDP datagrams (`RDUR`) between paired tokens. It never receives PINs, session keys, or plaintext media.

## Ports Required
- `47998/tcp` — Control signaling, Remote ID lookup, and fallback E2EE TCP bridge.
- `47999/udp` — Embedded RFC 5389 STUN reflector (`XOR-MAPPED-ADDRESS`) and fallback blind UDP forwarder.

## Option 1: Docker Compose (Recommended)
```bash
export RAGUDESK_RELAY_TOKEN="CHANGE_ME_SECRET"
docker compose -f docker-compose.relay.yml up -d --build
```

Or run `Dockerfile.relay` directly:
```bash
docker build -f Dockerfile.relay -t ragudesk-relay:2.0.0 .
docker run -d --name ragudesk-relay --restart unless-stopped \
  -p 47998:47998/tcp -p 47999:47999/udp \
  ragudesk-relay:2.0.0 --token "CHANGE_ME_SECRET" --verbose
```

## Option 2: systemd Service (Bare-Metal Linux VPS)
```bash
make ragudesk-relay
sudo install -m 0755 build/ragudesk-relay /usr/local/bin/ragudesk-relay
sudo install -m 0644 packaging/linux/ragudesk-relay.service /etc/systemd/system/ragudesk-relay.service
sudo systemctl daemon-reload
sudo systemctl enable --now ragudesk-relay
```
To require `--token <secret>`, add `--token CHANGE_ME_SECRET` to `ExecStart=` via `sudo systemctl edit ragudesk-relay`.

## Connecting Host & Client
- **Host (CLI — Linux / macOS / Windows)**:
  ```bash
  ragudesk-host --relay relay.example.com:47998 --relay-token "CHANGE_ME_SECRET"
  ```
- **Host (GTK4 / Cocoa / Direct2D UI)**: Open **Remote Relay**, enter `relay.example.com:47998` and optional auth token, then start the Host server. In GTK4, click **Test STUN NAT** to classify Cone NAT (P2P-ready) vs Symmetric NAT/CGNAT.
- **Client (attempts direct P2P UDP hole-punch first, auto-falls back to E2EE Relay on CGNAT)**:
  ```bash
  ragudesk-client --relay relay.example.com:47998 --relay-token "CHANGE_ME_SECRET" --remote-id RD-XXXX-XXXX --pin 123456
  ```
- Append `--force-relay` to skip direct P2P hole-punching and test or force blind E2EE relay transport.
