// External hotspot settings. Copy this file to wifi_local.h (same folder) and
// fill in your hotspot. wifi_local.h is git-ignored; never commit a password.
// Delete wifi_local.h to go back to the server's built-in access point.
//
// Both Picos use static IPs, so pick two free addresses on the hotspot's
// subnet. The values below are for an iPhone hotspot (subnet 172.20.10.0/28,
// phone at 172.20.10.1); turn on "Maximize Compatibility" so it uses 2.4 GHz.
// Android hotspots use other subnets; check the phone's hotspot settings.
#ifndef SKISIM_WIFI_LOCAL_H
#define SKISIM_WIFI_LOCAL_H

#define SKI_WIFI_EXTERNAL_AP 1

#define SKI_WIFI_SSID      "your-hotspot-name"
#define SKI_WIFI_PASSWORD  "your-hotspot-password"   // WPA2

#define SKI_SERVER_IP      "172.20.10.11"
#define SKI_CLIENT_IP      "172.20.10.12"
#define SKI_BODY_IP        "172.20.10.13"   // distinct free IP for the body unit
#define SKI_NETMASK        "255.255.255.240"
#define SKI_GATEWAY_IP     "172.20.10.1"

#endif // SKISIM_WIFI_LOCAL_H
