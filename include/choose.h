#ifndef LP_CHOOSE_H
#define LP_CHOOSE_H

/*
 * livepulser-agent --choose: shows the disks and network adapters of this machine
 * and lets the person pick what to measure. current_disk and current_network
 * preselect a choice ("overall", a path; "auto", "overall", an adapter name).
 * Returns 0 when chosen, 2 when cancelled, 130 when interrupted, 1 on error.
 */
int lp_choose_main(const char *current_disk, const char *current_network, const char *choice_file);

#endif
