# Install (generic)

The full step by step, with the Invi specifics, lives in the private repository. This is the
part anyone can follow.

## Gateway

1. `pip install ".[voice,mic]"` and download a Piper voice (`.onnx` + `.json`).
2. Make the certificate the watch will pin, using the gateway's fixed IP:
   `python tools/make_dev_cert.py certs --host 192.168.0.10`
3. Create a token per person with `watchgw.auth.TokenAuth(path=...).add("name")`; it is shown once and only its hash is stored.
4. Build your server from `watchgw.Gateway` (your `brain`) and `watchgw.server.WatchServer`, with an
   `ssl.SSLContext` loaded from the certificate and key. Listen on your LAN, open the port only for your private network.
5. Try it with your own voice before any hardware: `python tools/talk.py --host IP --port 8443 --cafile certs/gateway.pem`.

## Watch

1. Do `docs/BRING-UP.md` steps 1 and 2 first (vendor example runs, screen lights up).
2. `$env:WATCH_TOKEN`, `$env:WIFI_PASS`, then
   `python tools/make_watch_config.py --host IP --cert certs/gateway.pem --device pulso-01 --wifi-ssid NAME`
   writes `firmware/include/config.h` (git-ignored, contains secrets).
3. `cd firmware && pio run -t upload && pio device monitor`.
4. Implement `WatchIo` one layer at a time following `docs/BRING-UP.md`. The screen design to follow is `design/watch-ui.html`.

The hardware layer has not run on a device yet; treat every step on the watch as unverified until it passes its check.
