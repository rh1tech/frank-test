/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * rf_rm2.h — bring up the slave's RM2 once and report what it found.
 */
#ifndef RF_RM2_H
#define RF_RM2_H

#include "link_proto.h"

void rf_rm2_run(link_rf_result_t *out);

#endif /* RF_RM2_H */
