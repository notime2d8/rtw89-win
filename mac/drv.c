// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win mac: the driver calls whose fallbacks mac80211 makes in driver-ops.c/.h, for drivers written for the
 * older interface. rtw88 has bss_info_changed (not vif_cfg_changed/link_info_changed), sta_add/sta_remove (not
 * sta_state), and emulates channel contexts (no assign_vif_chanctx; the channel comes through config()).
 * With wiphy->mtx held, as the call sites already were for rtw89.
 */
#include "mac.h"

/* drv_vif_cfg_changed(): the vif-wide part goes to bss_info_changed with the link's bss_conf */
void mac_drv_vif_cfg_changed (struct mac_hw *mh, struct ieee80211_vif *vif, u64 changed)
{
	if (mh->ops->vif_cfg_changed)
		mh->ops->vif_cfg_changed(&mh->hw, vif, changed);
	else if (mh->ops->bss_info_changed)
		mh->ops->bss_info_changed(&mh->hw, vif, &vif->bss_conf, changed);
}

/* drv_link_info_changed() */
void mac_drv_link_info_changed (struct mac_hw *mh, struct ieee80211_vif *vif, struct ieee80211_bss_conf *bc,
	u64 changed)
{
	if (mh->ops->link_info_changed)
		mh->ops->link_info_changed(&mh->hw, vif, bc, changed);
	else if (mh->ops->bss_info_changed)
		mh->ops->bss_info_changed(&mh->hw, vif, bc, changed);
}

/* drv_sta_state(): without sta_state the driver learns the station at AUTH -> ASSOC (sta_add, with the
   association's rates and capabilities in place) and forgets it at ASSOC -> AUTH (sta_remove) */
int mac_drv_sta_state (struct mac_hw *mh, struct ieee80211_vif *vif, struct ieee80211_sta *sta,
	enum ieee80211_sta_state old_state, enum ieee80211_sta_state new_state)
{
	if (mh->ops->sta_state)
		return mh->ops->sta_state(&mh->hw, vif, sta, old_state, new_state);
	if (old_state == IEEE80211_STA_AUTH && new_state == IEEE80211_STA_ASSOC)
		return mh->ops->sta_add ? mh->ops->sta_add(&mh->hw, vif, sta) : 0;
	if (old_state == IEEE80211_STA_ASSOC && new_state == IEEE80211_STA_AUTH) {
		if (mh->ops->sta_remove)
			mh->ops->sta_remove(&mh->hw, vif, sta);
	}
	return 0;
}

/* sta->uploaded: what the driver may be shown by the iterators and ieee80211_find_sta() */
bool mac_drv_sta_known (const struct mac_hw *mh, enum ieee80211_sta_state state)
{
	if (mh->ops->sta_state)
		return state != IEEE80211_STA_NOTEXIST;
	return state >= IEEE80211_STA_ASSOC;
}

/* channel contexts emulated by the driver (ieee80211_emulate_*): it takes the channel from hw->conf */
bool mac_drv_chanctx_emulated (const struct mac_hw *mh)
{
	return mh->ops->add_chanctx == ieee80211_emulate_add_chanctx || !mh->ops->assign_vif_chanctx;
}

int mac_drv_assign_vif_chanctx (struct mac_hw *mh, struct ieee80211_vif *vif, struct ieee80211_chanctx_conf *conf)
{
	if (!mh->ops->assign_vif_chanctx)
		return 0;
	return mh->ops->assign_vif_chanctx(&mh->hw, vif, &vif->bss_conf, conf);
}

void mac_drv_unassign_vif_chanctx (struct mac_hw *mh, struct ieee80211_vif *vif, struct ieee80211_chanctx_conf *conf)
{
	if (mh->ops->unassign_vif_chanctx)
		mh->ops->unassign_vif_chanctx(&mh->hw, vif, &vif->bss_conf, conf);
}

/* ---- the emulation itself (mac80211 chan.c ieee80211_emulate_*_chanctx): the context's chandef becomes the
   device's operating channel ---- */
int ieee80211_emulate_add_chanctx (struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *conf)
{
	struct mac_hw *mh = mac_hw(hw);

	hw->conf.chandef = conf->def;
	hw->conf.radar_enabled = conf->radar_enabled;
	mh->emu_chandef = conf->def;
	mh->emu_chandef_valid = true;
	return mh->ops->config(hw, -1, IEEE80211_CONF_CHANGE_CHANNEL);
}

void ieee80211_emulate_remove_chanctx (struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *conf)
{
	struct mac_hw *mh = mac_hw(hw);

	(void)conf;
	hw->conf.radar_enabled = false;
	mh->emu_chandef_valid = false;
}

void ieee80211_emulate_change_chanctx (struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *conf, uint32_t changed)
{
	struct mac_hw *mh = mac_hw(hw);

	(void)changed;
	hw->conf.chandef = conf->def;
	mh->emu_chandef = conf->def;
	mh->emu_chandef_valid = true;
	mh->ops->config(hw, -1, IEEE80211_CONF_CHANGE_CHANNEL);
}

int ieee80211_emulate_switch_vif_chanctx (struct ieee80211_hw *hw, struct ieee80211_vif_chanctx_switch *vifs, int n_vifs,
	enum ieee80211_chanctx_switch_mode mode)
{
	(void)hw;
	(void)vifs;
	(void)n_vifs;
	(void)mode;
	return -EOPNOTSUPP;
}

/* ieee80211_find_sta_by_ifaddr(): a station the driver knows, on the interface with address localaddr (any if
   NULL). RCU reader or wiphy->mtx, like ieee80211_find_sta(). */
struct ieee80211_sta *linuxkpi_ieee80211_find_sta_by_ifaddr (struct ieee80211_hw *hw, const uint8_t *addr,
	const uint8_t *localaddr)
{
	struct mac_hw *mh = mac_hw(hw);
	struct ieee80211_sta *found = NULL;
	struct mac_sta *ms;

	mac_read_lock(mh);
	list_for_each_entry_rcu(ms, &mh->sta_list, list) {
		if (!mac_drv_sta_known(mh, READ_ONCE(ms->state)) || !ether_addr_equal(ms->sta.addr, addr))
			continue;
		if (localaddr && !ether_addr_equal(ms->mv->vif.addr, localaddr))
			continue;
		found = &ms->sta;
		break;
	}
	mac_read_unlock(mh);
	return found;
}
