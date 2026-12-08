// SPDX-License-Identifier: GPL-2.0-or-later
#include "model/memo.h"
#include "nwchem/nwchem.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_deck.h"

namespace mf {
static NwchemGeneratedInput generation(const Document &d) {
    const auto check = validateNwchem(d);
    if (!check.errors.isEmpty())
        throw ValidationFailure(check);
    const auto &cfg = nwchemConfig(d);
    const auto resolved = resolveCalculation(d, cfg);
    return renderNwchemDeck(buildNwchemDeck(d, cfg, resolved, /*planOnly=*/false));
}
NwchemGeneratedInput generateNwchemInput(const Document &d) {
    thread_local Memo<Document, NwchemGeneratedInput> memo;
    return memo.get(d, [&] { return generation(d); });
}
QString nwchemInput(const Document &d) {
    return generateNwchemInput(d).text;
}
} // namespace mf
