# Your network: copy this file to wifi_credentials.py on the board and set it there.
# git ignores wifi_credentials.py, so it is never committed.
WIFI_SSID = "YOUR_WIFI_SSID"
WIFI_PASSWORD = "YOUR_WIFI_PASSWORD"

# The traffic check: an HTTP server on your LAN that answers a HEAD request, such as your
# router's web page. Give an address, not a name: a DNS lookup would block the event loop.
PROBE_IP = "192.168.1.1"
PROBE_PORT = 80
