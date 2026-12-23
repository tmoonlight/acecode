#pragma once

#include "config/models_dev_catalog.hpp"

#include <string>

namespace acecode {

// Static application label for first-party usage reporting. Never a credential.
inline constexpr char kAceClientHeader[] = "X-ACE-Client";
inline constexpr char kAceClientName[] = "ACECode";

// Canonical first-party ACEModel catalog entry shared by every UI surface.
// Model context values are local fallbacks; valid `/models` metadata wins.
// The returned object has process lifetime so callers may safely retain its
// address while running a synchronous picker or serializer.
const ProviderEntry& acemodel_catalog_provider();

// Case-insensitive identity check for deduplicating external catalog entries.
bool is_acemodel_provider_id(const std::string& provider_id);

// Case-insensitive lookup against the canonical ACEModel model list. The
// returned pointer has process lifetime.
const ModelEntry* find_acemodel_catalog_model(const std::string& model_id);

// Matches a first-party ACEModel service address while tolerating surrounding
// whitespace, URL case, and trailing slashes. The service answers on the
// catalog address and on the signed-in account address (DesktopCatalog::endpoint).
// Both are the same relay, so a policy keyed on "is this ACEModel" covers both.
bool is_acemodel_base_url(const std::string& base_url);

// The HTTP header map compares names case-insensitively. Keep overrides intact.
template<class Headers>
void add_acemodel_client_marker(Headers& headers, const std::string& base_url) {
    if (is_acemodel_base_url(base_url)) headers.emplace(kAceClientHeader, kAceClientName);
}

// True when `url` is the given API route (for example "/responses") directly
// under an ACEModel service address: HTTPS only, default port, query and
// fragment ignored. Look-alike hosts, other ports and other paths do not match.
bool is_acemodel_request_url(const std::string& url, const std::string& endpoint_suffix);

} // namespace acecode
