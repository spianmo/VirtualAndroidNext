// SPDX-License-Identifier: GPL-2.0-or-later
//
// Apple's public CA certificates the signer puts into a signature's chain:
// Apple Worldwide Developer Relations Certification Authority G3 (the issuer of
// Apple Development certificates) and Apple Root CA (pack/data/, README.md).
#pragma once

#include <vector>

#include "x509.h"

namespace van::pack {

const std::vector<Certificate> &apple_certificates();

} // namespace van::pack
