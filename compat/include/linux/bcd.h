/* rtw88win compat: BCD helpers (rtw88 main.h includes this header). One byte, like Linux's: rtw88 passes a
   whole register value shifted down (phy.c bcd_to_dec_pwr_by_rate) and counts on the rest being dropped. */
#ifndef _LINUX_BCD_H
#define _LINUX_BCD_H
static inline unsigned int bcd2bin (unsigned char val)
{
	return (val & 0x0f) + (val >> 4) * 10;
}

static inline unsigned char bin2bcd (unsigned int val)
{
	return (unsigned char)(((val / 10) << 4) + val % 10);
}
#endif
