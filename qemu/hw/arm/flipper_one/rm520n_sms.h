/*
 * The RM520N model's SMS: its memories, the routes received messages take,
 * what a message is (TS 23.040's TPDUs, as they come and go), and where
 * that is kept between runs
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_RM520N_SMS_H
#define HW_ARM_FLIPPER_ONE_RM520N_SMS_H

/* its memories, as the RM520N's AT+CPMS has them: "SM", the SIM's (50
 * messages), "ME", the module's (255); numbered as QMI's storage types
 * (UIM, NV) */
enum { SMS_SM, SMS_ME, SMS_MEMS };
#define SMS_SM_SLOTS    50
#define SMS_ME_SLOTS    255
#define SMS_STORAGE_NONE 0xff
#define SMS_PDU_MAX     176             /* an SMSC's address (12 octets at
                                           most), then a TPDU (164) */

/* a message's status, as QMI's tags number them */
enum { SMS_MT_READ, SMS_MT_UNREAD, SMS_MO_SENT, SMS_MO_UNSENT };

/* the classes (TS 23.038), as QMI's: 0-3, and none; the actions a class's
 * route takes, as QMI's receipt actions */
enum { SMS_CLASS_NONE = 4, SMS_CLASSES };
enum { SMS_DISCARD, SMS_STORE, SMS_TRANSFER, SMS_TRANSFER_ACK };

/* the alphabets (TS 23.038); the TE's character sets (+CSCS) */
enum { SMS_GSM7, SMS_8BIT, SMS_UCS2 };
enum { SMS_CSCS_GSM, SMS_CSCS_IRA, SMS_CSCS_UCS2 };

typedef struct {
    uint8_t tag;                        /* SMS_MT_READ ... */
    uint8_t len;                        /* its PDU's (0: the slot free) */
    uint8_t pdu[SMS_PDU_MAX];           /* its SMSC's address, its TPDU */
} RmSms;

typedef struct {
    RmSms mem[SMS_MEMS][SMS_ME_SLOTS];
    uint8_t route_storage[SMS_CLASSES]; /* each class's route: where */
    uint8_t route_action[SMS_CLASSES];  /* ... and what (SMS_STORE ...) */
    bool report_to_client;              /* (Set Routes' status reports) */
    char smsc[24];                      /* the SMSC's number ("+" ...) */
    uint8_t mr;                         /* the last TP-MR given */
    uint8_t cpms[2];                    /* AT+CPMS's mem1 and mem2 */
    uint8_t cnmi[5];                    /* AT+CNMI's */
    char *file;                         /* where it is kept (JSON) */
} RmSmsStore;

/* a TPDU, as read */
typedef struct {
    int mti;                            /* (with whose it is: 0 DELIVER;
                                           1 SUBMIT; 2 STATUS-REPORT, or
                                           COMMAND, the modem's) */
    int mr;                             /* (SUBMIT, COMMAND, STATUS-REPORT) */
    int pid, dcs;
    int cls;                            /* 0-3, SMS_CLASS_NONE */
    int alphabet;                       /* SMS_GSM7 ... */
    bool mwi_discard;                   /* (its DCS: "discard message") */
    bool udhi;                          /* a header in its user data */
    char addr[48];                      /* its OA, DA or RA, as text */
    int addr_type;                      /* ... its type of address */
    int udl;                            /* its user data's length (septets
                                           in GSM 7-bit), */
    int ud;                             /* ... where that starts */
    int vp;                             /* (SUBMIT: TP-VP's offset, 0) */
} SmsTpdu;

int sms_slots(int mem);
void sms_load(RmSmsStore *st, const char *file, const char *smsc);
void sms_save(RmSmsStore *st);

bool sms_parse(const uint8_t *t, int n, bool from_ms, SmsTpdu *p);
int sms_tpdu_off(const uint8_t *pdu, int len);
int sms_count(RmSmsStore *st, int mem);
int sms_put(RmSmsStore *st, int mem, int index, uint8_t tag,
            const uint8_t *pdu, int len);
void sms_drop(RmSmsStore *st, int mem, int index);
int sms_replaces(RmSmsStore *st, int mem, const SmsTpdu *p);
int sms_submit(RmSmsStore *st, const uint8_t *raw, int n, uint8_t *out,
               SmsTpdu *p);
int sms_addr_text(const uint8_t *a, int n, bool rp, char *out, int outn);
int sms_addr_bcd(const char *num, bool rp, uint8_t *out);
int sms_gsm7_unpack(const uint8_t *ud, int octets, int skip, int septets,
                    uint8_t *out);
uint32_t sms_gsm7_ucs(uint8_t c, bool ext);
int sms_gsm7_of(uint32_t u, uint8_t *out);
void sms_gsm7_text(GString *out, const uint8_t *sept, int n);
int sms_gsm7_pack(const uint8_t *sept, int n, int fill, uint8_t *out);
int sms_te_septets(const char *in, int n, int cscs, uint8_t *out, int max);
void sms_te_text(GString *out, const uint8_t *sept, int n, int cscs);
void sms_te_str(GString *out, const char *s, int cscs);
bool sms_te_ascii(const char *in, int cscs, char *out, int max);

#endif
