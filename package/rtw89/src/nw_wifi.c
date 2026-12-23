/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Top-level Rtw89Wifi entrypoint bridging unmodified Linux cfg80211/mac80211 +
 * rtw89_8852be into UniXNU's nw_abi.h station interface. */
#include "lx_pci.h"
#include "lx_plat.h"
#include <net/mac80211.h>
#include "nw_mainline.h"
#include "nw_wifi.h"
#include "nw_board.h"
#include "nw_events.h"
#include "nw_control_endpoint.h"

extern int rtw89_8852be_nw_init(void);
extern void rtw89_8852be_nw_exit(void);
int lx_init_cfg80211_init(void);
int lx_init_ieee80211_init(void);
void lx_exit_cfg80211_exit(void);
void lx_exit_ieee80211_exit(void);

struct nw_wifi_stats nw_wifi_stats;
static struct ieee80211_hw *g_hw;
static bool cfg_started, mac_started, pci_started;
static spinlock_t g_diag_lock;
static bool g_diag_lock_init;
static char g_diag_summary[256];
static char g_country[3] = "XX";

void nw_wifi_hw_ready(struct ieee80211_hw *hw) { g_hw = hw; }
void nw_wifi_set_platform(const struct lx_platform *p) { lx_plat = p; }
void nw_wifi_irq_mode(int delivered) { lx_irq_polling(!delivered); }
void nw_wifi_poll(void) { nw_mainline_poll(); nw_wifi_control_poll(); }

void nw_wifi_irq_pending(uint32_t vectors) {
  if (!nw_board) return;
  while (vectors) {
    unsigned bit = (unsigned)__builtin_ctz(vectors);
    vectors &= vectors - 1u;
    lx_irq_raise((unsigned int)(nw_board->irq_base + (int)bit));
  }
}

unsigned nw_wifi_wait_ms(unsigned maximum) {
  if (nw_mainline_pending() || nw_wifi_control_pending()) return 0;
  unsigned bounded = nw_mainline_next_wait_ms(maximum);
  return bounded == 0 ? 0 : lx_next_wait_ms(bounded);
}

void nw_wifi_tx_reasons(char *text, int size) {
  if (text && size > 0) snprintf(text, (size_t)size, "rtw89-pci");
}

void nw_wifi_link_state(char *text, int size) {
  if (!text || size <= 0) return;
  struct nw_wifi_status st;
  nw_wifi_status_get(&st);
  if (!g_hw || st.state != NW_STA_UP) {
    text[0] = 0;
    return;
  }
  snprintf(text, (size_t)size, "freq %u rssi %d tx %u.%u Mbps phy %u mcs %u nss %u bw %u",
           st.freq_mhz, (int)st.signal_dbm, st.tx_rate_100kbps / 10u, st.tx_rate_100kbps % 10u,
           st.phy_mode, st.mcs, st.nss, st.bw_code);
}

size_t nw_wifi_diag_summary(char *text, size_t size) {
  if (!text || !size) return 0;
  if (!g_diag_lock_init) { text[0] = 0; return 0; }
  lx_shared_spin_lock(&g_diag_lock);
  snprintf(text, size, "%s", g_diag_summary);
  lx_shared_spin_unlock(&g_diag_lock);
  return strlen(text);
}

void nw_wifi_country_get(char cc[3]) {
  if (!cc) return;
  if (!g_diag_lock_init) { cc[0] = 'X'; cc[1] = 'X'; cc[2] = 0; return; }
  lx_shared_spin_lock(&g_diag_lock);
  memcpy(cc, g_country, 3);
  lx_shared_spin_unlock(&g_diag_lock);
}

int nw_wifi_m3_request(int enter) { (void)enter; return -EOPNOTSUPP; }
int nw_wifi_m3_state(void) { return NW_M3_AWAKE; }

static void diag_refresh(void) {
  if (!g_hw || !g_diag_lock_init || !g_hw->wiphy) return;
  struct wiphy *wiphy = g_hw->wiphy;
  const struct ieee80211_regdomain *rd = rcu_dereference_rtnl(wiphy->regd);
  char cc[3] = "XX";
  if (rd && rd->alpha2[0] >= 'A' && rd->alpha2[0] <= 'Z' &&
      rd->alpha2[1] >= 'A' && rd->alpha2[1] <= 'Z') {
    cc[0] = rd->alpha2[0];
    cc[1] = rd->alpha2[1];
    cc[2] = 0;
  }
  lx_shared_spin_lock(&g_diag_lock);
  snprintf(g_diag_summary, sizeof g_diag_summary,
           "rtw89: cc=%s bss=%d frames=%u", cc, nw_wifi_bss_count(), nw_wifi_stats.frames);
  memcpy(g_country, cc, 3);
  lx_shared_spin_unlock(&g_diag_lock);
}

int nw_wifi_start(const struct lx_platform *p, const struct nw_board *b) {
  lx_plat = p;
  nw_board = b;
  if (!g_diag_lock_init) { spin_lock_init(&g_diag_lock); g_diag_lock_init = true; }
  g_diag_summary[0] = 0;
  g_country[0] = 'X'; g_country[1] = 'X'; g_country[2] = 0;
  nw_wifi_buffer_pool_configure(8 * 1024 * 1024);
  lx_root_init();
  int r = nw_mainline_init();
  if (r) goto fail;
  r = lx_init_cfg80211_init();
  if (r) goto fail;
  cfg_started = true;
  r = lx_init_ieee80211_init();
  if (r) goto fail;
  mac_started = true;
  nw_wifi_stats.stage = 1;
  r = rtw89_8852be_nw_init();
  if (r) goto fail;
  pci_started = true;
  nw_wifi_stats.stage = 2;
  return 0;
fail:
  nw_wifi_stats.last_err = r;
  nw_wifi_stop();
  lx_log(3, "rtw89: driver start failed: %d", r);
  return r;
}

int nw_wifi_step(void) {
  static unsigned last_frames;
  nw_wifi_control_poll();
  lx_pump();
  nw_mainline_run();
  static u64 next_diag;
  if (g_hw && lx_now_ms() >= next_diag) {
    next_diag = lx_now_ms() + 1000;
    diag_refresh();
  }
  const unsigned f = nw_wifi_stats.frames;
  const int moved = (f != last_frames);
  last_frames = f;
  return moved || nw_mainline_pending() || nw_wifi_control_pending() || lx_next_wait_ms(1000) == 0;
}

void nw_wifi_stop(void) {
  nw_mainline_shutdown();
  nw_wifi_control_shutdown();
  if (pci_started) { rtw89_8852be_nw_exit(); pci_started = false; }
  if (mac_started) { lx_exit_ieee80211_exit(); mac_started = false; }
  if (cfg_started) { lx_exit_cfg80211_exit(); cfg_started = false; }
  g_hw = 0;
  nw_wifi_buffer_pool_configure(0);
}
