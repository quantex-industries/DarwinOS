# Internet on the iPod nano through your Pixel (Bluetooth tethering)

The iPod nano 7G has **no Wi-Fi**. It gets online the same way a laptop does with
"Bluetooth tethering": the iPod connects to your phone over Bluetooth (the PAN
profile), and the phone shares its own Wi-Fi or mobile data with it. Android phones
(Pixels included) can do this. iPhones cannot: they refuse to pair with the iPod.

What you need on the iPod (copied by the installer, or by hand):

| File on your PC (NanoApps checkout)              | On the iPod                |
|--------------------------------------------------|----------------------------|
| `build/firmware/Library/resident.hbapp`          | `D:\Library\resident.hbapp` |
| `build/firmware/Library/netd.hbapp`              | `D:\Library\netd.hbapp`     |

Both files go together (the new resident needs the new netd). The iPod must be on
firmware 1.1.2. Restart the iPod after copying.

## 1. Pair the Pixel with the iPod (once)

1. **iPod:** Settings > Bluetooth > turn Bluetooth **On**. Stay on this screen.
2. **Pixel:** Settings > Connected devices > **Pair new device**. Stay on this screen:
   while it is open the Pixel is visible to the iPod, and the iPod to the Pixel.
3. **iPod:** wait until your Pixel's name appears in the device list, then tap it.
   (If it never appears, tap "iPod" / the iPod's name on the Pixel's list instead.)
4. **Pixel:** a "Pair with iPod?" request appears. If both screens show a 6-digit
   code, check they match. Tap **Pair**. Do **not** tick "Allow access to contacts".
5. The iPod may show the Pixel as **Connected for about a second and then Not
   Connected**. **That is normal and not a failure.** The iPod's own Bluetooth only
   knows how to play music to headphones; it tries to do that with the phone, the
   phone is not a speaker, so that connection closes. The pairing itself is kept.
   Tethering uses its own connection (step 3) and does not need the iPod to say
   "Connected" here.
6. Check that the pairing was saved: the Pixel lists the iPod under
   **Saved devices**, and the iPod still lists the Pixel. On a PC (USB, File
   Explorer, hidden items shown) the file
   `D:\iPod_Control\Device\Bluetooth\btdevices.plist` now exists. If that file is
   missing, the iPod did not store the pairing: forget the iPod on the Pixel and
   pair again from step 1.

## 2. Turn on tethering on the Pixel

**Pixel:** Settings > Network & internet > **Hotspot & tethering** >
**Bluetooth tethering** > On.

The phone must have internet itself (Wi-Fi or mobile data). Some carriers block or
charge for tethering. Android switches Bluetooth tethering off again when Bluetooth
is turned off or the phone restarts; switch it back on if it does.

## 3. Connect from the iPod

**iPod:** Settings > **Tethering** (the row under Bluetooth), or the Personal Hotspot
page in Darwin's Settings.

1. Turn the **Tethering** switch on.
2. The **Phone** row shows your Pixel. Tap it to choose a different paired phone.
3. The status goes *Connecting* > *Linking* > *Getting IP* and then shows the iPod's
   **IP address** (normally `192.168.44.x`). That usually takes 3 to 10 seconds.
4. Tap the IP address row to run a quick test: it looks up and fetches
   `https://connectivitycheck.gstatic.com/generate_204`. "OK, TLS 1.3, ... ms" means
   the internet, DNS and HTTPS all work.

If you leave the switch on, the iPod reconnects by itself after a restart (about 15
seconds after boot) and keeps retrying (every 2 to 30 s) while the phone is away.

**Set the iPod's date and time correctly** (Settings > General > Date & Time). HTTPS
checks certificate dates. A wrong clock gives "certificate expired" errors in Safari
and in the test.

### What the status messages mean

| iPod shows                     | Meaning and what to do |
|--------------------------------|------------------------|
| Bluetooth off                  | Turn on Settings > Bluetooth on the iPod. |
| None paired / Pair your phone  | Do step 1. |
| Phone not answering            | The Pixel is out of range, its Bluetooth is off, or it is asleep with Bluetooth restricted. Wake it and keep it close. |
| Turn on Bluetooth tethering    | The Pixel accepted the connection and then closed it after about a second. Android does exactly this when **Bluetooth tethering is off**. Do step 2. The iPod retries by itself; switch Tethering off and on to retry at once. |
| Phone refused: re-pair?        | The link dropped before the network channel opened. Usually the phone no longer trusts the iPod's pairing. Forget the iPod on the Pixel, forget the Pixel on the iPod, then pair again. |
| Phone refused: tethering on?   | The phone refused the network channel. Check step 2. |
| Phone refused PAN setup        | The phone answered but refused the network role. Turn Bluetooth tethering off and on. |
| No IP from phone               | The link is up, but the phone gave no address. Turn Bluetooth tethering off and on. Check that the phone itself is online. |
| Connection dropped / Link stalled | The link was lost after working. It reconnects by itself. |
| Unsupported                    | This iPod is not on firmware 1.1.2. |

## Using it together with AirPods or headphones

Headphones stay connected. The iPod uses one Bluetooth radio for both, so heavy
downloads can make music stutter. Tethering never opens anything on the headphones,
and audio never opens anything on the phone. This combination has not been tested on
hardware yet. If music cuts out, pause the download or switch Tethering off.

## Collecting a log (works on Windows)

`./start trace` needs Linux or macOS. On Windows, use the log file the iPod writes
itself:

1. Reproduce the problem with **Settings > Tethering open on the iPod**. That screen
   saves the log every second. Elsewhere the log is saved about once a minute.
2. Plug the iPod into the PC. Open `D:\Library\Logs\netd.log` in Notepad. The
   previous boot's log is `D:\Library\Logs\netd.prev.log`.

The file starts with what the iPod knows about pairing:

```
=== netd log: iPod up 63.512 s (times below: netd clock, s since netd loaded) ===
paired db /iPod_Control/Device/Bluetooth/btdevices.plist: ok, 2 device(s), 1 can tether
  dev 0: AA:BB:CC:DD:EE:01 cod=0x5a020c tether-ok "Pixel 11"
  dev 1: 11:22:33:44:55:66 cod=0x240418 audio/other "AirPods Pro"
selected dev 0, Tethering switch saved on
```

Then it lists events (`t=` seconds, raw values in hex) and a `STATUS` line whenever
the state changes. Useful tags:

| Tag | Meaning |
|-----|---------|
| `START a b` | Tethering switched on toward phone `a:b` (address bytes 0-2, 3-5). |
| `CONNECT r cid` | Opening the network channel (L2CAP PSM 0x000F). `r` = 0 means sent. |
| `L2CFM a b` | The phone's answer: `a` = cid + (result << 16), where result 0 = accepted. Other results are the Bluetooth stack's codes (L2CAP: 0x0002 PSM not supported, 0x0003 security block, 0x0004 no resources). |
| `L2OPEN mtu` | Channel open, then BNEP setup. |
| `BNEPUP mtu` / `IPUP ip gw` / `DNS a b` | Network up, address from the phone, DNS servers. |
| `L2DISC a b` | The phone or the stack closed the channel (raw callback arguments). |
| `FAIL why raw` | Attempt ended. `why` = the HB_NET_FAIL code (1 refused, 2 timeout, 3 setup, 4 dropped, 5 DHCP, 6 BT off, 7 stall, 8 tethering off on phone, 9 pairing refused). For 8, `raw` = ms between the channel opening and the drop. |
| `PEERCH n psm` | Channels the iPod still had to the phone when the attempt ended. |
| `PEERUP n psm` | The phone's Bluetooth link appeared (psm 0x0019 = the iPod's music connection attempt). netd connects at once instead of waiting. |
| `BNCTRL` / `BNEXT` | BNEP control messages from the phone (filter requests are answered). |
| `NETDINIT ok fails` | netd loaded. `ok` = 0 means the firmware did not match (unsupported). |

### The "connects for a second, then disconnects" symptom

| Where you see it | Cause | What the logs show |
|------------------|-------|--------------------|
| iPod Settings > Bluetooth, right after pairing or tapping the Pixel | The iPod's music profile (A2DP) has nothing to connect to on a phone. **Expected.** | netd: `PEERUP .. psm=0x19`, if Tethering is on. Phone HCI log: Disconnection Complete, reason 0x13 or 0x16. |
| Pixel shows the iPod "Connected" briefly after pairing | Android found no profile on the iPod that it uses, so it closes the idle link. **Expected.** | HCI reason 0x13 (remote user terminated) or 0x16 (local host terminated). |
| iPod Tethering status while Bluetooth tethering is off on the Pixel | Android accepts the channel, then its PAN service drops it ("BT tethering is off"). | `L2OPEN`, `BNEPUP`, `L2DISC`, `FAIL 8 <ms>`. |
| Pairing or encryption refused | The phone lost or rejected the pairing key. | `CONNECT`, `L2DISC` before `L2OPEN`, `FAIL 9`. HCI reason 0x05 (authentication failure), 0x06 (PIN or key missing) or 0x3D (MIC failure). |
| Radio / power management | Out of range, or a role-switch or sniff negotiation failed. | `FAIL 4` while online. HCI reason 0x08 (supervision timeout), 0x22/0x23 (LMP response timeout / transaction collision) or 0x24 (LMP PDU not allowed). |

The iPod's firmware does not expose HCI disconnect reasons to NanoApps, so netd
logs only the L2CAP-level events above. To see the exact HCI reason, capture it on
the Pixel:

1. Pixel: Settings > About phone > tap Build number 7 times. Then Settings > System >
   Developer options > **Enable Bluetooth HCI snoop log** = Enabled. Turn Bluetooth
   off and on.
2. Reproduce the problem.
3. On the PC, install Android platform-tools and run `adb bugreport bug.zip`. Inside,
   open `FS/data/misc/bluetooth/logs/btsnoop_hci.log` with Wireshark and filter
   `bthci_evt.code == 0x05`. Each Disconnection Complete event shows its Reason.

## For developers: the networking API

Apps include `hb_net.h` (BSD-style IPv4 sockets, DNS, TLS 1.2/1.3) and `hb_tether.h`
(paired phones, connect/disconnect, status wording). See those headers in the NanoApps
SDK (`sdk/`). Settings pages should call `hb_tether_load_devices()`,
`hb_tether_select()`, `hb_tether_connect()`, `hb_tether_disconnect()`,
`hb_tether_status()` and `hb_tether_hint()`. These share the saved state with the
built-in Settings > Tethering screen.
