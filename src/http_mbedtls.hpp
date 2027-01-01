// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

/** @file
 * @brief Internal verified TLS transport for the Linux HTTP client.
 */
#pragma once

#include "http_transport.hpp"
#include <filesystem>

namespace reader::http_detail {
/** @brief Open Linux HTTPS with the configured CA file or detected system certificate paths.
 * @param endpoint Owning parsed address whose hostname must match the peer certificate.
 * @param control Operation cancellation and absolute budgets, copied into the stream.
 * @return Owning TLS 1.2+ stream with mandatory peer/name verification.
 * Throws ReaderError(IO_ERROR) on configuration, network, TLS or budget failures.
 */
std::unique_ptr<Transport> connectMbedTls(const Endpoint &endpoint, const Control &control);

/** @brief Open a TLS connection with an explicitly selected trust file.
 * @param endpoint Owning parsed address; its hostname is authenticated against the certificate.
 * @param control Absolute operation budget and cancellation, copied into the owned transport.
 * @param caFile Nonempty PEM/DER CA file, selected by a trusted caller. It replaces system roots.
 * @return Owning synchronous stream with mandatory peer/name verification and TLS 1.2 or newer.
 * Throws ReaderError(IO_ERROR) on trust, connection, TLS, cancellation or deadline failures.
 * All TLS C callback storage is owned by the returned stream. There is no verification bypass.
 * This overload allows isolated loopback tests without modifying the system trust store.
 */
std::unique_ptr<Transport> connectMbedTls(const Endpoint &endpoint, const Control &control,
                                          const std::filesystem::path &caFile);
} // namespace reader::http_detail
