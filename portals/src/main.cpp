// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "service.h"

int main(int argc, char** argv)
{
    return vela::portal::run(argc, argv, QStringLiteral(VELA_FILES_BINARY));
}
