/* The PHY tables through rtw_parse_tbl_phy_cond() against a second parser written with shifts and masks only,
 * for every RFE type and cut: the same writes in the same order, and never a condition mark as an address. */
#include "main.h"
#include "phy.h"
#include "rtw8821c_table.h"

#undef printf
int printf (const char *fmt, ...);
static u32 got[20000][2], want[20000][2];
static u32 n_got, n_want;

static void rec (struct rtw_dev *d, const struct rtw_table *t, u32 a, u32 v)
{
	if (n_got < 20000) { got[n_got][0] = a; got[n_got][1] = v; }
	n_got++;
}

static void plain (const u32 *p, u32 n, u32 cut, u32 pkg, u32 intf, u32 rfe)
{
	u32 i, c = 0;
	int match = 1, skip = 0;

	n_want = 0;
	for (i = 0; i + 1 < n; i += 2) {
		u32 a = p[i];

		if (a & 0x80000000u) {
			switch ((a >> 28) & 3) {
			case 3: match = 1; skip = 0; break;
			case 2: match = !skip; break;
			default: c = a; break;
			}
		} else if (a & 0x40000000u) {
			if (skip) {
				match = 0;
			} else {
				match = (!((c >> 24) & 15) || ((c >> 24) & 15) == cut) &&
					(!((c >> 12) & 15) || ((c >> 12) & 15) == pkg) &&
					(!((c >> 8) & 15) || ((c >> 8) & 15) == intf) && (c & 0xff) == rfe;
				skip = match;
			}
		} else if (match) {
			want[n_want][0] = a; want[n_want][1] = p[i + 1]; n_want++;
		}
	}
}

/* The power table gives each rate its offset from its section's last rate; a wrong BCD conversion once sent most rates
 * at the chip's highest power. */
static int power_tests (int *checks)
{
	static const s8 ofdm[] = { 8, 8, 8, 8, 6, 4, 2, 0 }, vht[] = { 10, 10, 10, 8, 6, 4, 2, 0, -2, -4 };
	static struct rtw_dev dev;
	static struct rtw_chip_info chip;
	int fail = 0, i;

	chip.id = RTW_CHIP_TYPE_8821C;
	chip.is_pwr_by_rate_dec = true;
	dev.chip = &chip;
	rtw_load_table(&dev, &rtw8821c_bb_pg_type0_tbl);
	rtw_phy_tx_power_by_rate_config(&dev.hal);
	for (i = 0; i < 8; i++, (*checks)++)
		if (dev.hal.tx_pwr_by_rate_offset_5g[0][DESC_RATE6M + i] != ofdm[i]) {
			printf("FAIL: 5 GHz power offset of OFDM rate %d: %d\n", i, dev.hal.tx_pwr_by_rate_offset_5g[0][DESC_RATE6M + i]);
			fail++;
		}
	for (i = 0; i < 10; i++, (*checks)++)
		if (dev.hal.tx_pwr_by_rate_offset_5g[0][DESC_RATEVHT1SS_MCS0 + i] != vht[i]) {
			printf("FAIL: 5 GHz power offset of VHT MCS %d: %d\n", i, dev.hal.tx_pwr_by_rate_offset_5g[0][DESC_RATEVHT1SS_MCS0 + i]);
			fail++;
		}
	return fail;
}

int table_tests (int *checks)
{
	static struct rtw_dev dev;
	static struct rtw_chip_info chip;
	const struct rtw_table *t[] = { &rtw8821c_mac_tbl, &rtw8821c_agc_tbl, &rtw8821c_agc_btg_type2_tbl,
		&rtw8821c_bb_tbl, &rtw8821c_rf_a_tbl };
	const char *name[] = { "mac", "agc", "agc_btg_type2", "bb", "rf_a" };
	int fail = power_tests(checks), k;
	u32 rfe, cut, i;

	chip.id = RTW_CHIP_TYPE_8821C;
	dev.chip = &chip;
	dev.hci.type = RTW_HCI_TYPE_SDIO;
	for (k = 0; k < 5; k++)
		for (rfe = 0; rfe < 8; rfe++)
			for (cut = 0; cut < 4; cut++) {
				struct rtw_table x = { t[k]->data, t[k]->size, NULL, rec, 0 };
				int bad = 0;

				dev.efuse.rfe_option = rfe;
				dev.hal.cut_version = cut;
				rtw_phy_setup_phy_cond(&dev, 0);
				n_got = 0;
				rtw_parse_tbl_phy_cond(&dev, &x);
				plain(t[k]->data, t[k]->size, cut ? cut : 15, 15, 4, rfe);
				if (n_got != n_want || memcmp(got, want, n_want * 8))
					bad = 1;
				for (i = 0; i < n_got && !bad; i++)
					bad = (got[i][0] & 0xc0000000u) != 0;
				(*checks)++;
				if (bad) {
					fail++;
					printf("  FAIL table %s rfe %u cut %u: %u writes, should be %u\n", name[k], rfe,
					       cut, n_got, n_want);
				}
			}
	return fail;
}
