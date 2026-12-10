/*
 * BCM43602A1 (7.35.177.56) Cortex-R4 WPA3-SAE + 802.11r (FT) Firmware Patch
 *
 * Implements host-offloaded WPA3-SAE and 802.11r Fast BSS Transition AP support
 * with zero data-plane overhead:
 *  - Incoming SAE (auth_alg == 3) and FT (auth_alg == 2) Auth frames are
 *    intercepted in wlc_ap_authresp (ROM 0x34464 via 1 hardware TCAM slot) and
 *    forwarded to brcmfmac via WLC_E_AUTH_IND (event 4, auth_type = auth_alg,
 *    raw 802.11 Auth frame payload).
 *  - Outgoing SAE / FT Auth frames from hostapd arrive via the "sae_tx" bsscfg
 *    iovar, are transmitted via wlc_frame_get_mgmt + wlc_sendctl, and on seq 2
 *    success (SAE Confirm or FT Auth Resp) mark the STA's SCB authenticated.
 *  - Custom RSN IE (+ optional MDIE + optional RSNXE) from hostapd is stored
 *    per-bsscfg via "sae_rsnie" and emitted in Beacons & ProbeResp by hooking
 *    RAM wlc_akm_build_rsn_ie (0x19ac9c).
 *  - Incoming AssocReq / ReassocReq RSN IEs with AKM 00-0F-AC:04 (FT-PSK),
 *    00-0F-AC:08 (SAE), or 00-0F-AC:09 (FT-SAE) are accepted by hooking RAM
 *    wlc_wpa_auth_parse_rsn_ie (0x19b024 / 0x19b05a), keeping 100% hardware
 *    AES-CCMP + BIP offload intact.
 *  - For FT-enabled BSSes (MDIE present in sae_rsnie), RAM
 *    wlc_ap_process_assocreq_done (0x1a0f8e) stashes the firmware-built
 *    (Re)AssocResp body without transmitting yet so hostapd can validate FT
 *    IEs, install the PTK, and append RSNIE + MDIE + FTIE via the
 *    "ft_assocresp" bsscfg iovar before final over-the-air transmission.
 */
#include <stdint.h>
#include <stddef.h>

/* ROM / RAM function addresses (Thumb bit = 1 for indirect calls) */
typedef void *(*wlc_bsscfg_find_by_wlcif_fn)(void *wlc, void *wlcif);
typedef void  (*wlc_bss_mac_event_fn)(void *wlc, void *bsscfg, uint32_t msg,
				      const uint8_t *addr, uint32_t status,
				      uint32_t reason, uint32_t auth_type,
				      void *data, uint32_t datalen);
typedef void *(*wlc_frame_get_mgmt_fn)(void *wlc, uint16_t fc,
				       const uint8_t *da, const uint8_t *sa,
				       const uint8_t *bssid, uint32_t body_len,
				       uint8_t **pbody);
typedef int   (*wlc_sendctl_fn)(void *wlc, void *pkt, void *qi, void *scb,
				void *bsscfg, uint32_t rate_override,
				void *key, void *cb);
typedef void  (*osl_pktfree_fn)(void *osh, void *pkt, int send);
typedef void *(*wlc_scblookup_fn)(void *wlc, void *bsscfg, const uint8_t *ea);
typedef void  (*wlc_scb_set_auth_fn)(void *scb, int auth, int rssi, int band);
typedef int   (*wlc_wpa_akm2auth_fn)(const uint8_t *akm, uint16_t *auth_out, int flag);
typedef int   (*wlc_mfp_doiovar_fn)(void *ctx, const void *vi, uint32_t actionid,
				    const char *name, void *params, uint32_t plen,
				    void *arg, uint32_t alen, uint32_t vsize,
				    void *wlcif);
typedef uint8_t *(*wlc_akm_build_rsn_ie_fn)(void *wlc, void *bsscfg,
					    uint8_t *buf, int buflen);

#define fn_bsscfg_find  ((wlc_bsscfg_find_by_wlcif_fn)0x000452f1)
#define fn_bss_event    ((wlc_bss_mac_event_fn)0x00023065)
#define fn_get_mgmt     ((wlc_frame_get_mgmt_fn)0x000283fd)
#define fn_sendctl      ((wlc_sendctl_fn)0x0002ad99)
#define fn_sendctl_ram  ((wlc_sendctl_fn)0x00195401)
#define fn_pktfree      ((osl_pktfree_fn)0x000079b1)
#define fn_scblookup    ((wlc_scblookup_fn)0x00072c0d)
#define fn_scb_set_auth ((wlc_scb_set_auth_fn)0x00072759)
#define fn_wpa_akm2auth ((wlc_wpa_akm2auth_fn)0x00188dc1)
#define fn_orig_mfp_iov ((wlc_mfp_doiovar_fn)0x001ad7e1)

/* Broadcom IOVAR descriptor (12 bytes) */
struct bcm_iovar {
	const char *name;
	uint16_t varid;
	uint16_t flags;
	uint16_t type;
	uint16_t minlen;
};

#define IOV_SVAL(id) ((id) * 2 + 1)
#define IOV_GVAL(id) ((id) * 2)
#define IOVT_BUFFER  8

#define MAX_SAE_BSS     8
#define MAX_RSNIE_LEN   128
#define MAX_FT_PENDING  4
#define MAX_FT_BODY_LEN 256
#define EID_MDIE        54

struct sae_bss_entry {
	void *bsscfg;
	uint8_t len;
	uint8_t has_ft;
	uint8_t ie[MAX_RSNIE_LEN];
};

struct ft_pending_entry {
	void *bsscfg;
	void *qi;
	uint32_t rate;
	uint16_t fc;
	uint16_t body_len;
	uint8_t da[6];
	uint8_t valid;
	uint8_t pad;
	uint8_t body[MAX_FT_BODY_LEN];
};

struct ft_hook_ctx {
	void *bsscfg;
	uint32_t rate;
	uint32_t fc;
	const uint8_t *da;
	uint32_t status;
	uint32_t body_len;
	uint8_t **pbody_plus6_slot;
};

static struct sae_bss_entry sae_bss[MAX_SAE_BSS];
static struct ft_pending_entry ft_pending[MAX_FT_PENDING];
static uint8_t ft_pending_rr;

/* Replacement mfp_iovars table (pointed to by 0x1ed4f0) */
static const char str_sae_tx[]       = "sae_tx";
static const char str_sae_rsnie[]    = "sae_rsnie";
static const char str_ft_assocresp[] = "ft_assocresp";

__attribute__((used, section(".rodata.iovars")))
const struct bcm_iovar sae_mfp_iovars[6] = {
	{ (const char *)0x0009a9ec, 0, 0x0004, 0x0006, 0 },  /* "mfp" */
	{ (const char *)0x001d5550, 1, 0x0040, 0x0008, 0 },  /* "bip" */
	{ str_sae_tx,               2, 0x0000, IOVT_BUFFER, 0 },
	{ str_sae_rsnie,            3, 0x0000, IOVT_BUFFER, 0 },
	{ str_ft_assocresp,         4, 0x0000, IOVT_BUFFER, 0 },
	{ NULL, 0, 0, 0, 0 }
};

static void my_memcpy(void *dst, const void *src, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	while (n--)
		*d++ = *s++;
}

static int mac_equal(const uint8_t *a, const uint8_t *b)
{
	for (int i = 0; i < 6; i++) {
		if (a[i] != b[i])
			return 0;
	}
	return 1;
}

static uint8_t ie_has_eid(const uint8_t *buf, uint32_t len, uint8_t target_eid)
{
	uint32_t pos = 0;
	while (pos + 2 <= len) {
		uint8_t eid = buf[pos];
		uint8_t elen = buf[pos + 1];
		if (pos + 2 + elen > len)
			break;
		if (eid == target_eid)
			return 1;
		pos += 2 + elen;
	}
	return 0;
}

static struct sae_bss_entry *find_sae_entry(void *bsscfg, int alloc)
{
	int free_idx = -1;
	for (int i = 0; i < MAX_SAE_BSS; i++) {
		if (sae_bss[i].bsscfg == bsscfg)
			return &sae_bss[i];
		if (free_idx < 0 && sae_bss[i].bsscfg == NULL)
			free_idx = i;
	}
	if (alloc && free_idx >= 0) {
		sae_bss[free_idx].bsscfg = bsscfg;
		sae_bss[free_idx].len = 0;
		sae_bss[free_idx].has_ft = 0;
		return &sae_bss[free_idx];
	}
	return NULL;
}

__attribute__((used))
static int sae_enabled_for_bss(void *bsscfg)
{
	struct sae_bss_entry *e = find_sae_entry(bsscfg, 0);
	return (e && e->len > 0);
}

__attribute__((used))
static int ft_enabled_for_bss(void *bsscfg)
{
	struct sae_bss_entry *e = find_sae_entry(bsscfg, 0);
	return (e && e->len > 0 && e->has_ft);
}

/*
 * Hook 1: Incoming SAE (auth_alg == 3) and FT (auth_alg == 2) Auth handler
 * called from TCAM stub at ROM 0x34464.
 * Forwards full 802.11 Auth frame (24-byte hdr + body) via WLC_E_AUTH_IND (4)
 * with auth_type = auth_alg. Returns 1 if handled, 0 to fall through to ROM.
 */
static uint8_t sae_rx_frame[384];

__attribute__((used))
int sae_rx_auth_c(void *wlc, void *bsscfg, const uint8_t *hdr,
		  const uint8_t *body, uint32_t body_len)
{
	if (body_len < 6)
		return 0;
	uint16_t auth_alg = (uint16_t)body[0] | ((uint16_t)body[1] << 8);
	if (auth_alg == 2 && !ft_enabled_for_bss(bsscfg))
		return 0;
	if (auth_alg == 3 && !sae_enabled_for_bss(bsscfg))
		return 0;
	if (body_len > sizeof(sae_rx_frame) - 24)
		body_len = sizeof(sae_rx_frame) - 24;
	my_memcpy(sae_rx_frame, hdr, 24);
	my_memcpy(sae_rx_frame + 24, body, body_len);
	/* WLC_E_AUTH_IND = 4, sa = hdr + 10, auth_type = auth_alg (2=FT, 3=SAE) */
	fn_bss_event(wlc, bsscfg, 4, hdr + 10, 0, 0, auth_alg,
		     sae_rx_frame, 24 + body_len);
	return 1;
}

/*
 * Assembly trampoline jumped to via TCAM slot 202 at ROM 0x34464:
 *   r4 = wlc, r6 = bsscfg, r8 = body, r9 = hdr + 10 (SA),
 *   [sp + 456] = body_len
 * Original instruction at 0x34464: ldrh.w r2, [r8, #2] (4 bytes)
 * If *(uint16_t *)r8 is 2 (FT) or 3 (SAE), forward to host and exit via 0x346a4.
 */
__attribute__((naked, used))
void sae_authresp_trampoline(void)
{
	__asm__ volatile (
		"ldrh.w r2, [r8, #0]\n"          /* auth_alg */
		"cmp    r2, #3\n"                /* WLAN_AUTH_SAE? */
		"beq    2f\n"
		"cmp    r2, #2\n"                /* WLAN_AUTH_FT? */
		"bne    1f\n"
	"2:\n"
		"ldr    r3, [sp, #456]\n"        /* body_len */
		"sub    sp, #8\n"
		"str    r3, [sp, #0]\n"          /* arg5: body_len */
		"mov    r0, r4\n"                /* arg1: wlc */
		"mov    r1, r6\n"                /* arg2: bsscfg */
		"sub.w  r2, r9, #10\n"           /* arg3: hdr (r9 = hdr + 10) */
		"mov    r3, r8\n"                /* arg4: body */
		"bl     sae_rx_auth_c\n"
		"add    sp, #8\n"
		"cbz    r0, 1f\n"                /* fall through if not enabled */
		"ldr    pc, =0x000346a5\n"       /* clean wlc_ap_authresp exit */
	"1:\n"
		"ldrh.w r2, [r8, #2]\n"          /* original instr at 0x34464 */
		"ldr    pc, =0x00034469\n"       /* resume ROM at 0x34468 */
	);
}

/*
 * Hook 2: Extended mfp doiovar handler (pointed to by 0x1ed4ec).
 * Handles "sae_tx" (id=2), "sae_rsnie" (id=3), and "ft_assocresp" (id=4);
 * forwards "mfp"/"bip" to stock handler.
 */
__attribute__((used))
int sae_mfp_doiovar(void *ctx, const void *vi, uint32_t actionid,
		    const char *name, void *params, uint32_t plen,
		    void *arg, uint32_t alen, uint32_t vsize, void *wlcif)
{
	void *wlc;
	void *bsscfg;

	if (actionid < 4)
		return fn_orig_mfp_iov(ctx, vi, actionid, name, params, plen,
				       arg, alen, vsize, wlcif);

	wlc = *(void **)ctx;
	bsscfg = fn_bsscfg_find(wlc, wlcif);
	if (!bsscfg)
		return -1;

	/* id=2: "sae_tx" (SET) — raw 802.11 Auth frame (24-byte hdr + body) */
	if (actionid == IOV_SVAL(2)) {
		const uint8_t *frame = (const uint8_t *)arg;
		if (!frame || alen < 30 || alen > 512)
			return -2; /* BCME_BADARG */

		const uint8_t *da = frame + 4;
		const uint8_t *sa = (const uint8_t *)bsscfg + 222;    /* cur_etheraddr */
		const uint8_t *bssid = (const uint8_t *)bsscfg + 216; /* BSSID */
		const uint8_t *body = frame + 24;
		uint32_t body_len = alen - 24;
		uint16_t auth_alg = (uint16_t)body[0] | ((uint16_t)body[1] << 8);
		uint16_t auth_seq = (uint16_t)body[2] | ((uint16_t)body[3] << 8);
		uint16_t auth_status = (uint16_t)body[4] | ((uint16_t)body[5] << 8);

		/* Lookup/create SCB; on SAE Confirm or FT Auth Resp success mark authenticated */
		void *scb = fn_scblookup(wlc, bsscfg, da);
		if (scb && (auth_alg == 3 || auth_alg == 2) &&
		    auth_seq == 2 && auth_status == 0) {
			int8_t bss_idx = *((const int8_t *)bsscfg + 68);
			fn_scb_set_auth(scb, 1, bss_idx, 0);
		}

		uint8_t *pbody = NULL;
		void *pkt = fn_get_mgmt(wlc, 0x00b0, da, sa, bssid, body_len, &pbody);
		if (!pkt || !pbody)
			return -3; /* BCME_NOMEM */

		my_memcpy(pbody, body, body_len);

		/* qi = bsscfg->enable ? bsscfg->wlcif->qi : wlc->active_queue */
		uint8_t bss_en = *((const uint8_t *)bsscfg + 6);
		void *qi;
		if (bss_en) {
			void *cfg_wlcif = *(void **)((const uint8_t *)bsscfg + 12);
			qi = *(void **)((const uint8_t *)cfg_wlcif + 12);
		} else {
			qi = *(void **)((const uint8_t *)wlc + 0x5e4);
		}
		fn_sendctl(wlc, pkt, qi, scb, bsscfg, 0, NULL, NULL);
		return 0;
	}

	/* id=3: "sae_rsnie" (SET/GET) — per-bsscfg RSN IE (+ optional MDIE + RSNXE) */
	if (actionid == IOV_SVAL(3)) {
		if (alen > MAX_RSNIE_LEN)
			return -2;
		int clear = (alen == 0) || (alen == 1 && ((const uint8_t *)arg)[0] == 0);
		struct sae_bss_entry *e = find_sae_entry(bsscfg, !clear);
		if (!e)
			return clear ? 0 : -3;
		if (clear) {
			e->bsscfg = NULL;
			e->len = 0;
			e->has_ft = 0;
		} else {
			my_memcpy(e->ie, arg, alen);
			e->len = (uint8_t)alen;
			e->has_ft = ie_has_eid(e->ie, alen, EID_MDIE);
		}
		return 0;
	}
	if (actionid == IOV_GVAL(3)) {
		struct sae_bss_entry *e = find_sae_entry(bsscfg, 0);
		uint8_t len = e ? e->len : 0;
		if (alen < len)
			return -4;
		if (len > 0)
			my_memcpy(arg, e->ie, len);
		return 0;
	}

	/* id=4: "ft_assocresp" (SET/GET) — release stashed (Re)AssocResp + hostapd IEs */
	if (actionid == IOV_GVAL(4)) {
		if (arg && alen >= 1)
			((uint8_t *)arg)[0] = 1;
		return 0;
	}
	if (actionid == IOV_SVAL(4)) {
		const uint8_t *in = (const uint8_t *)arg;
		if (!in || alen < 8 || alen > 512)
			return -2; /* BCME_BADARG */

		struct ft_pending_entry *slot = NULL;
		for (int i = 0; i < MAX_FT_PENDING; i++) {
			if (ft_pending[i].valid &&
			    ft_pending[i].bsscfg == bsscfg &&
			    mac_equal(ft_pending[i].da, in)) {
				slot = &ft_pending[i];
				break;
			}
		}
		if (!slot)
			return -1; /* no stashed (Re)AssocResp for this STA */

		slot->valid = 0;
		uint32_t ft_ie_len = alen - 8;
		uint32_t total_len = (uint32_t)slot->body_len + ft_ie_len;
		const uint8_t *sa = (const uint8_t *)bsscfg + 222;
		const uint8_t *bssid = (const uint8_t *)bsscfg + 216;
		uint8_t *pbody = NULL;

		void *pkt = fn_get_mgmt(wlc, slot->fc, slot->da, sa, bssid,
					total_len, &pbody);
		if (!pkt || !pbody)
			return -3; /* BCME_NOMEM */

		my_memcpy(pbody, slot->body, slot->body_len);
		/* Apply hostapd's status code (little-endian uint16 at body[2..3]) */
		pbody[2] = in[6];
		pbody[3] = in[7];
		if (ft_ie_len > 0)
			my_memcpy(pbody + slot->body_len, in + 8, ft_ie_len);

		void *scb = fn_scblookup(wlc, bsscfg, slot->da);
		fn_sendctl_ram(wlc, pkt, slot->qi, scb, bsscfg, slot->rate,
			       NULL, NULL);
		return 0;
	}

	return -23; /* BCME_UNSUPPORTED */
}

/*
 * Hook 3: RAM wlc_akm_build_rsn_ie (0x19ac9c).
 * If custom sae_rsnie is configured for this bsscfg, emit it directly;
 * otherwise fall through to stock 0x19aca0.
 */
__attribute__((used))
uint8_t *sae_build_rsn_ie_c(void *bsscfg, uint8_t *buf, int buflen)
{
	struct sae_bss_entry *e = find_sae_entry(bsscfg, 0);
	if (!e || e->len == 0)
		return NULL;
	if (buflen < (int)e->len)
		return buf;
	my_memcpy(buf, e->ie, e->len);
	return buf + e->len;
}

/*
 * Replaced at RAM 0x19ac9c (original 4 bytes: e92d 4ff0 = push {r4-r11, lr})
 */
__attribute__((naked, used))
void sae_build_rsn_ie_trampoline(void)
{
	__asm__ volatile (
		"push   {r0-r3, lr}\n"
		"mov    r0, r1\n"       /* bsscfg */
		"mov    r1, r2\n"       /* buf */
		"mov    r2, r3\n"       /* buflen */
		"bl     sae_build_rsn_ie_c\n"
		"cbz    r0, 1f\n"
		"add    sp, #16\n"      /* discard saved r0-r3 */
		"pop    {pc}\n"         /* return buf + len */
	"1:\n"
		"pop    {r0-r3, lr}\n"
		"stmdb  sp!, {r4, r5, r6, r7, r8, r9, sl, fp, lr}\n" /* orig @ 0x19ac9c */
		"ldr    pc, =0x0019aca1\n"
	);
}

/*
 * Hook 4a: RAM wlc_wpa_auth_parse_rsn_ie (0x19b024, 4 bytes: cmp r3, #2; bne 0x19b09e).
 * Accept:
 *  - AKM 2 (WPA2-PSK): stock
 *  - AKM 4 (FT-PSK): when FT enabled on bsscfg (r6), remap to 2 (optional MFP)
 *  - AKM 8 (SAE) / AKM 9 (FT-SAE): when enabled on bsscfg (r6), remap to 6 (MFP+SHA256)
 */
__attribute__((naked, used))
void sae_parse_akm_trampoline(void)
{
	__asm__ volatile (
		"cmp    r3, #2\n"
		"beq    2f\n"           /* stock WPA2-PSK */
		"cmp    r3, #4\n"       /* FT-PSK? */
		"beq    4f\n"
		"cmp    r3, #8\n"       /* SAE AKM? */
		"beq    5f\n"
		"cmp    r3, #9\n"       /* FT-SAE AKM? */
		"bne    3f\n"           /* reject */
		"push   {r0-r3, lr}\n"
		"mov    r0, r6\n"
		"bl     ft_enabled_for_bss\n"
		"cmp    r0, #0\n"
		"pop    {r0-r3, lr}\n"
		"beq    3f\n"
		"movs   r3, #6\n"       /* map FT-SAE -> PSK-SHA256 */
		"b      2f\n"
	"5:\n"
		"push   {r0-r3, lr}\n"
		"mov    r0, r6\n"       /* bsscfg */
		"bl     sae_enabled_for_bss\n"
		"cmp    r0, #0\n"
		"pop    {r0-r3, lr}\n"
		"beq    3f\n"           /* reject if SAE not enabled on this BSS */
		"movs   r3, #6\n"       /* map SAE -> PSK-SHA256 for MFP/SHA256 checks */
		"b      2f\n"
	"4:\n"
		"push   {r0-r3, lr}\n"
		"mov    r0, r6\n"       /* bsscfg */
		"bl     ft_enabled_for_bss\n"
		"cmp    r0, #0\n"
		"pop    {r0-r3, lr}\n"
		"beq    3f\n"           /* reject if FT not enabled on this BSS */
		"movs   r3, #2\n"       /* map FT-PSK -> WPA2-PSK (optional MFP) */
	"2:\n"
		"ldr    pc, =0x0019b029\n"
	"3:\n"
		"ldr    pc, =0x0019b09f\n"
	);
}

/*
 * Hook 4b: Called via BL replacement at RAM 0x19b05a (wlc_wpa_akm2auth).
 * Maps AKM 4 -> 2 and AKM 8/9 -> 6 in a temporary 4-byte copy so incoming
 * AssocReq / ReassocReq IE buffer is untouched.
 */
__attribute__((used))
int sae_wpa_akm2auth_hook(const uint8_t *akm, uint16_t *auth_out, int flag)
{
	if (akm[3] == 4) {
		uint8_t tmp[4] = { akm[0], akm[1], akm[2], 2 };
		return fn_wpa_akm2auth(tmp, auth_out, flag);
	}
	if (akm[3] == 8 || akm[3] == 9) {
		uint8_t tmp[4] = { akm[0], akm[1], akm[2], 6 };
		return fn_wpa_akm2auth(tmp, auth_out, flag);
	}
	return fn_wpa_akm2auth(akm, auth_out, flag);
}

/*
 * Hook 5: RAM wlc_ap_process_assocreq_done (0x1a0f8e, replacing bl 0x195400).
 * For FT-enabled BSSes with status == 0, stash the built (Re)AssocResp body,
 * point caller's [sp, #188] at slot->body + 6 (so 0x32cf0 reads valid memory),
 * free the original pkt immediately (zero leak), and wait for hostapd to send
 * "ft_assocresp" with RSNIE/MDIE/FTIE.
 */
__attribute__((used))
int ft_maybe_stash_assocresp(void *wlc, void *pkt, void *qi, void *scb,
			     const struct ft_hook_ctx *ctx)
{
	(void)scb;
	if (!ctx || ctx->status != 0 ||
	    !ft_enabled_for_bss(ctx->bsscfg) ||
	    ctx->body_len < 6 || ctx->body_len > MAX_FT_BODY_LEN)
		return 0;

	uint8_t *pbody_plus6 = *ctx->pbody_plus6_slot;
	if (!pbody_plus6)
		return 0;
	const uint8_t *pbody = pbody_plus6 - 6;

	/* Reuse existing slot for same (bsscfg, da), else free slot, else RR */
	int idx = -1;
	int free_idx = -1;
	for (int i = 0; i < MAX_FT_PENDING; i++) {
		if (ft_pending[i].valid &&
		    ft_pending[i].bsscfg == ctx->bsscfg &&
		    mac_equal(ft_pending[i].da, ctx->da)) {
			idx = i;
			break;
		}
		if (free_idx < 0 && !ft_pending[i].valid)
			free_idx = i;
	}
	if (idx < 0)
		idx = (free_idx >= 0) ? free_idx : (ft_pending_rr++ & (MAX_FT_PENDING - 1));

	struct ft_pending_entry *slot = &ft_pending[idx];
	slot->bsscfg = ctx->bsscfg;
	slot->qi = qi;
	slot->rate = ctx->rate;
	slot->fc = (uint16_t)ctx->fc;
	slot->body_len = (uint16_t)ctx->body_len;
	my_memcpy(slot->da, ctx->da, 6);
	my_memcpy(slot->body, pbody, ctx->body_len);
	slot->valid = 1;

	/* Keep [sp, #188] valid for 0x1a0f92 (-6) and 0x1a1104 (wlc_ap_process_assocreq_exit) */
	*ctx->pbody_plus6_slot = slot->body + 6;

	/* Free original pkt immediately: osh = *(void **)(wlc + 4) */
	void *osh = *(void **)((uint8_t *)wlc + 4);
	fn_pktfree(osh, pkt, 1);
	return 1;
}

__attribute__((naked, used))
void ft_sendctl_trampoline(void)
{
	__asm__ volatile (
		"push   {r0-r3, lr}\n"          /* sp -= 20 */
		"sub    sp, #36\n"              /* sp -= 36 (total 56, 8-byte aligned) */
		"str    r4, [sp, #4]\n"         /* ctx.bsscfg */
		"ldr    r12, [sp, #60]\n"       /* orig [sp, #4] = rate */
		"str    r12, [sp, #8]\n"        /* ctx.rate */
		"str    sl, [sp, #12]\n"        /* ctx.fc */
		"add.w  r12, fp, #10\n"         /* da = fp + 10 */
		"str    r12, [sp, #16]\n"       /* ctx.da */
		"ldrh.w r12, [r8, #104]\n"      /* status */
		"str    r12, [sp, #20]\n"       /* ctx.status */
		"ldr    r12, [sp, #104]\n"      /* orig [sp, #48] = body_len */
		"str    r12, [sp, #24]\n"       /* ctx.body_len */
		"add.w  r12, sp, #244\n"        /* orig sp + 188 = &pbody_plus6 */
		"str    r12, [sp, #28]\n"       /* ctx.pbody_plus6_slot */
		"add    r12, sp, #4\n"          /* &ctx */
		"str    r12, [sp, #0]\n"        /* arg5 = &ctx */
		"bl     ft_maybe_stash_assocresp\n"
		"add    sp, #36\n"
		"cbz    r0, 1f\n"
		"add    sp, #16\n"              /* discard saved r0-r3 */
		"movs   r0, #1\n"               /* wlc_sendctl success */
		"pop    {pc}\n"                 /* return to 0x1a0f92 */
	"1:\n"
		"pop    {r0-r3, lr}\n"          /* restore exact caller regs & sp */
		"ldr    r12, =0x00195401\n"     /* stock RAM wlc_sendctl */
		"bx     r12\n"
	);
}
