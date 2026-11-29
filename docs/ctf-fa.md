# Hardware Packet Offload (Northstar Flow Accelerator)

Upstream pull request [openwrt/openwrt#26789](https://github.com/openwrt/openwrt/pull/26789) implements a clean-room driver (`bgmac-fa`) for Broadcom's Northstar Flow Accelerator (GMAC3 + BCM53012 switch port 8 IMP0 at 2 Gbps + port 5 trap port).

The Netgear R8000's BCM4709A0 + BCM53012 rev 5 silicon includes the Flow Accelerator hardware (`GMAC3` core) and already uses port 8 (`eth2`) as its CPU port. This build tracks that PR (kernel 6.18) with a small R8000 devicetree patch (`patches/0003`) to enable port 5 as the trap port, plus `patches/0004` to fix kernel 6.18's 3rd-radio PCIe BAR allocation. Once `#26789` lands in official OpenWrt, `upstream/openwrt.conf` can switch directly to `openwrt/openwrt`.

## Tested results

- **Hardware offload (`[HW_OFFLOAD]`):**
  - 1500B routed TCP: **940 Mbit/s**, 0 retransmits, **99.8% CPU idle**
  - 1500B SNAT/NAT TCP: **941 Mbit/s**, 0 retransmits, **100.0% CPU idle**
  - MSS 300 (~340B) routed TCP: **742 Mbit/s (~393k pps)**, **99.9% CPU idle** (vs 296 Mbit/s @ ~80% CPU with software offload)
  - Double-NAT hairpins (`snat && dnat` on the same flow) fall back to software flowtable offload (`[OFFLOAD]`), as the hardware has one NAT slot per flow.
- **All 3 BCM43602 radios (`patches/0004`):** Fixes kernel 6.18 `pbus_size_mem()` alignment overflow on the PLX PEX8603 switch (`0001:01:00.0`) so `0001:04:00.0` (second 5 GHz radio) allocates its BARs cleanly.
- **IRQ balancing (`overlays/common/etc/init.d/r8000-wifi-irq`):** Pins `eth0` and `pcie0` (5 GHz High) to CPU0 and `eth2` and `pcie1` (2.4 GHz + 5 GHz Low) to CPU1.

## Enabling Hardware Offload

In `/etc/config/firewall` (or LuCI *Network > Firewall*):

```sh
uci set firewall.@defaults[0].flow_offloading='1'
uci set firewall.@defaults[0].flow_offloading_hw='1'
uci commit firewall
reboot
```

A preinit hook (`99_20_flow_accel`) switches `eth0` and `eth2` to `brcm-prepend` only when both flags are enabled. For a one-shot test, `touch /etc/fa-trial` before rebooting so `99_30_fa_trial` clears `flow_offloading_hw` after applying it once.
