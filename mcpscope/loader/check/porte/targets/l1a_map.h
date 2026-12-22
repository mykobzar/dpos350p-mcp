/* Attachment point of the L1-A code to the port E test. The port E function file named by L1-A: mcpscope/loader/src/pe_bus.c
 * (branch mcpscope/L1-a, commits 8fc5d29, 448ec25; description — pe_bus.h): pe_acquire = P-E5, pe_regr / pe_regw — exchange,
 * pe_release = P-E4. Substitutions that pe_bus.c itself provides for: REG32 (hw.h of this folder), PE_DELAY_US, PE_BARRIER. */
#define PE_DELAY_US(us) chk_delay_us(us)
#define PE_BARRIER() __asm__ volatile("" : : : "memory")
#define L1A_SOURCE "pe_bus.c"
#define L1A_RESET() (pe_d_out = 0)                 /* static state of the file after loading */
#define L1A_INIT() pe_acquire()
#define L1A_READ(a, d, n) pe_regr((a), (d), (n))
#define L1A_WRITE(a, d, n) pe_regw((a), (d), (n))
#define L1A_HANDOVER() pe_release()
#define L1A_HAS_STREAM 0                           /* the loader has no data output mode */
#define L1A_STREAM(on) ((void)(on))
