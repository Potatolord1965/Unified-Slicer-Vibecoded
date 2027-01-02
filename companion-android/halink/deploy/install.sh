#!/bin/bash
# Installs the printer link and its MQTT broker on an Ubuntu or Debian machine.
#   sudo bash install.sh <Home Assistant's address> <user who may add printers>
# Run it again to update; passwords, accounts and printers are kept.
set -euo pipefail

ha=${1:?Home Assistant address}
owner=${2:?user name}
here=$(cd "$(dirname "$0")" && pwd)
app=/opt/unified-printer-link
env=/etc/unified-printer-link.env
spool=/var/spool/unified-printer-link
conf=/etc/mosquitto/conf.d/unified-printer-link.conf
passwd=/etc/mosquitto/unified-printer-link.passwd
ha_login=/etc/unified-printer-link.home-assistant

[ "$(id -u)" = 0 ] || { echo "Run this with sudo."; exit 1; }
[[ $ha =~ ^[0-9]+(\.[0-9]+){3}$ ]] || { echo "Not an address: $ha"; exit 1; }
id "$owner" >/dev/null
if [ ! -f "$conf" ] && ss -Hltn 'sport = :1883' | grep -q .; then
    echo "Something else already uses port 1883 here, so nothing was changed."; exit 1
fi

echo "Installing Java and the MQTT broker..."
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends default-jre-headless mosquitto >/dev/null

id printer-link >/dev/null 2>&1 || useradd --system --user-group --no-create-home --shell /usr/sbin/nologin printer-link

if [ ! -f "$env" ] || [ ! -f "$ha_login" ] || [ ! -f "$passwd" ]; then
    link_pw=$(openssl rand -hex 16)
    ha_pw=$(openssl rand -hex 8)
    # mosquitto_passwd reads plain "user:password" lines and hashes them in place, which keeps
    # the passwords off the command line.
    (umask 077; printf 'printer-link:%s\nhomeassistant:%s\n' "$link_pw" "$ha_pw" > "$passwd.new")
    mosquitto_passwd -U "$passwd.new"
    chown root:mosquitto "$passwd.new"; chmod 640 "$passwd.new"; mv "$passwd.new" "$passwd"
    (umask 077
     printf 'MQTT_URL=tcp://127.0.0.1:1883\nMQTT_USER=printer-link\nMQTT_PASSWORD=%s\nSTATE_DIR=/var/lib/unified-printer-link\nINBOX_DIR=%s\n' "$link_pw" "$spool" > "$env"
     printf '%s\n' "$ha_pw" > "$ha_login")
fi

cat > "$conf" <<CONF
listener 1883
allow_anonymous false
password_file $passwd
CONF

# Only Home Assistant and this machine reach the broker.
mkdir -p /etc/systemd/system/mosquitto.service.d
cat > /etc/systemd/system/mosquitto.service.d/unified-printer-link.conf <<CONF
[Service]
IPAddressDeny=any
IPAddressAllow=localhost $ha
CONF

systemctl stop unified-printer-link 2>/dev/null || true
rm -rf "$app.new"
mkdir "$app.new"
cp -r "$here/bin" "$here/lib" "$app.new/"
chown -R root:root "$app.new"; chmod -R u=rwX,go=rX "$app.new"; chmod 755 "$app.new/bin/unified-printer-link"
rm -rf "$app.old"
[ ! -d "$app" ] || mv "$app" "$app.old"
mv "$app.new" "$app"
# The folder the owner drops sign-ins and printers in; nobody else can look inside. Files there
# take the folder's group, which lets the service read them.
install -d -o "$owner" -g printer-link -m 2770 "$spool"
install -m 644 "$here/unified-printer-link.service" /etc/systemd/system/

systemctl daemon-reload
systemctl enable -q mosquitto unified-printer-link
systemctl restart mosquitto
systemctl restart unified-printer-link
sleep 8
if ! systemctl is-active -q mosquitto || ! systemctl is-active -q unified-printer-link; then
    echo "It didn't start. What the log says:"
    journalctl -u mosquitto -u unified-printer-link -n 30 --no-pager
    exit 1
fi
rm -rf "$app.old"

me=$(ip -4 route get "$ha" | sed -n 's/.* src \([0-9.]*\).*/\1/p')
cat <<DONE

Installed and running.

In Home Assistant: Settings > Devices & services > Add integration > MQTT, then enter
  Broker    $me
  Port      1883
  User      homeassistant
  Password  $(cat "$ha_login")
DONE
