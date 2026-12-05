#include "af_prompt.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace af {
namespace {

struct Word {
    std::string text;   /* lower-cased, punctuation stripped */
    size_t start = 0;
    size_t end = 0;
};

bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '\'' || c == '-';
}

std::vector<Word> tokenise(const char* prompt) {
    std::vector<Word> out;
    if (!prompt) return out;
    const char* p = prompt;
    while (*p) {
        while (*p && !isWordChar(*p)) ++p;
        if (!*p) break;
        Word w;
        w.start = static_cast<size_t>(p - prompt);
        const char* s = p;
        while (*p && isWordChar(*p)) ++p;
        w.end = static_cast<size_t>(p - prompt);
        std::string raw(s, p - s);
        for (char& c : raw) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        w.text = raw;
        out.push_back(w);
    }
    return out;
}

bool isNumber(const std::string& s) {
    if (s.empty()) return false;
    bool digit = false, dot = false;
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c))) { digit = true; continue; }
        if (c == '.' && !dot) { dot = true; continue; }
        return false;
    }
    return digit;
}

float toFloat(const std::string& s) {
    return static_cast<float>(std::atof(s.c_str()));
}

bool anyOf(const std::string& w, const char* const* list, int n) {
    for (int i = 0; i < n; ++i) {
        if (w == list[i]) return true;
    }
    return false;
}

/* A token is recorded for the UI's "understood" list. */
void record(PromptParse* out, const std::string& text, const char* field, int* matched) {
    if (!out) { ++*matched; return; }
    if (out->tokenCount < 32) {
        PromptToken& t = out->tokens[out->tokenCount];
        std::snprintf(t.text, sizeof(t.text), "%s", text.c_str());
        std::snprintf(t.field, sizeof(t.field), "%s", field);
        ++out->tokenCount;
    }
    ++*matched;
}

/* ---- colour vocabulary ------------------------------------------------------------------- */
struct NamedColour { const char* word; float rgb[3]; };

/* Approximate linear-sRGB reflectances for the common colour words. These are BASE COLOURS, not
   display values: a "navy" garment is a very dark blue with a slight desaturation, and the shader
   will add the lighting. Values are deliberately mid-range so an over-bright light does not clip. */
const NamedColour kColours[] = {
    {"black",       {0.020f, 0.020f, 0.022f}},
    {"charcoal",    {0.045f, 0.046f, 0.050f}},
    {"white",       {0.860f, 0.860f, 0.845f}},
    {"ivory",       {0.820f, 0.795f, 0.720f}},
    {"grey",        {0.240f, 0.245f, 0.250f}},
    {"gray",        {0.240f, 0.245f, 0.250f}},
    {"silver",      {0.640f, 0.650f, 0.660f}},
    {"red",         {0.420f, 0.045f, 0.040f}},
    {"crimson",     {0.330f, 0.020f, 0.035f}},
    {"maroon",      {0.140f, 0.020f, 0.030f}},
    {"orange",      {0.520f, 0.180f, 0.030f}},
    {"yellow",      {0.640f, 0.520f, 0.070f}},
    {"gold",        {0.700f, 0.520f, 0.140f}},
    {"green",       {0.075f, 0.230f, 0.080f}},
    {"olive",       {0.190f, 0.200f, 0.070f}},
    {"teal",        {0.040f, 0.200f, 0.190f}},
    {"cyan",        {0.060f, 0.400f, 0.450f}},
    {"blue",        {0.045f, 0.110f, 0.360f}},
    {"navy",        {0.020f, 0.040f, 0.140f}},
    {"purple",      {0.180f, 0.060f, 0.290f}},
    {"violet",      {0.250f, 0.090f, 0.400f}},
    {"magenta",     {0.420f, 0.050f, 0.280f}},
    {"pink",        {0.640f, 0.290f, 0.330f}},
    {"brown",       {0.160f, 0.085f, 0.045f}},
    {"tan",         {0.400f, 0.270f, 0.170f}},
    {"beige",       {0.560f, 0.480f, 0.370f}},
    {"cream",       {0.700f, 0.640f, 0.520f}},
    {"bronze",      {0.330f, 0.200f, 0.090f}},
    {"copper",      {0.450f, 0.220f, 0.110f}},
};
const int kColourCount = static_cast<int>(sizeof(kColours) / sizeof(kColours[0]));

bool colourFor(const std::string& w, float rgb[3]) {
    for (int i = 0; i < kColourCount; ++i) {
        if (w == kColours[i].word) {
            rgb[0] = kColours[i].rgb[0];
            rgb[1] = kColours[i].rgb[1];
            rgb[2] = kColours[i].rgb[2];
            return true;
        }
    }
    return false;
}

bool isGarmentWord(const std::string& w) {
    static const char* const k[] = {"shirt", "tshirt", "tee", "t-shirt", "trouser", "trousers",
                                    "clothes", "clothing", "jacket", "jeans", "suit", "coat",
                                    "armour", "armor", "dress", "gown", "sweater", "hoodie",
                                    "clothes", "uniform", "outfit", "suit"};
    return anyOf(w, k, static_cast<int>(sizeof(k) / sizeof(k[0])));
}

bool isHairWord(const std::string& w) {
    static const char* const k[] = {"hair", "braid", "braids", "ponytail", "bun", "afro", "mohawk",
                                    "locks", "dreadlocks", "bald", "buzz", "bob", "bangs", "fringe",
                                    "curls", "undercut", "sidecut", "pigtails", "pigtail", "twintails"};
    return anyOf(w, k, static_cast<int>(sizeof(k) / sizeof(k[0])));
}

bool isEyeWord(const std::string& w) {
    return w == "eye" || w == "eyes" || w.rfind("eyed", 0) == 0;
}

/* Curated IRIS base reflectances (linear-sRGB) for the canonical eye-colour words, converted from
   the 3D4ME display swatches (see docs/REFERENCE_3d4me_options.md). Used when a prompt names an eye
   colour ("<colour> eyes"); any other colour word falls back to a lifted generic value at the call
   site so unusual iris colours still resolve to something plausible. */
struct NamedEyeColour { const char* word; float rgb[3]; };
const NamedEyeColour kEyeColours[] = {
    {"brown",  {0.125f, 0.060f, 0.029f}},
    {"hazel",  {0.235f, 0.168f, 0.048f}},
    {"green",  {0.070f, 0.216f, 0.115f}},
    {"blue",   {0.095f, 0.205f, 0.372f}},
    {"grey",   {0.242f, 0.278f, 0.333f}},
    {"gray",   {0.242f, 0.278f, 0.333f}},
    {"amber",  {0.450f, 0.240f, 0.020f}},
    {"violet", {0.130f, 0.075f, 0.340f}},
    {"black",  {0.030f, 0.020f, 0.015f}},
};
const int kEyeColourCount = static_cast<int>(sizeof(kEyeColours) / sizeof(kEyeColours[0]));
bool eyeColourFor(const std::string& w, float rgb[3]) {
    for (int i = 0; i < kEyeColourCount; ++i) {
        if (w == kEyeColours[i].word) {
            rgb[0] = kEyeColours[i].rgb[0];
            rgb[1] = kEyeColours[i].rgb[1];
            rgb[2] = kEyeColours[i].rgb[2];
            return true;
        }
    }
    return false;
}

/* Clothing-fabric presets harvested from the 3D4ME donor (docs/REFERENCE_3d4me_options.md): each names a
   garment surface finish as a roughness/metalness pair. They ride the existing cloth_roughness /
   cloth_metalness spec scalars (<0 => material default), so a prompt that names no fabric keeps today's
   bytes exactly. NOTE: "leather" is intentionally absent here -- it already drives the leather-armour
   outfit path, and overloading it would change existing deterministic prompts. Leather garments still
   read correctly through that outfit. */
struct NamedFabric { const char* word; float roughness; float metalness; };
const NamedFabric kFabrics[] = {
    {"cotton", 0.90f, 0.00f},
    {"silk",   0.32f, 0.02f},
    {"satin",  0.22f, 0.05f},
    {"denim",  0.84f, 0.00f},
    {"latex",  0.12f, 0.08f},
};
const int kFabricCount = static_cast<int>(sizeof(kFabrics) / sizeof(kFabrics[0]));
bool fabricValuesFor(const std::string& w, float* roughness, float* metalness) {
    for (int i = 0; i < kFabricCount; ++i) {
        if (w == kFabrics[i].word) {
            *roughness = kFabrics[i].roughness;
            *metalness = kFabrics[i].metalness;
            return true;
        }
    }
    return false;
}

/* Maps a body noun onto the af_spec field it names, writing `value` (centimetres). One table, so
   the noun-before-number and number-before-noun paths cannot drift apart. */
const char* setBodyCm(af_spec* spec, const std::string& noun, float value) {
    if (noun == "waist") { spec->waist_cm = value; return "waist_cm"; }
    if (noun == "hip" || noun == "hips") { spec->hip_cm = value; return "hip_cm"; }
    if (noun == "chest" || noun == "bust") { spec->chest_cm = value; return "chest_cm"; }
    if (noun == "neck") { spec->neck_cm = value; return "neck_cm"; }
    if (noun == "thigh") { spec->thigh_cm = value; return "thigh_cm"; }
    if (noun == "calf") { spec->calf_cm = value; return "calf_cm"; }
    if (noun == "bicep" || noun == "arm") { spec->bicep_cm = value; return "bicep_cm"; }
    if (noun == "shoulder" || noun == "shoulders") { spec->shoulder_width_cm = value; return "shoulder_width_cm"; }
    if (noun == "inseam") { spec->inseam_cm = value; return "inseam_cm"; }
    if (noun == "head") { spec->head_circumference_cm = value; return "head_circumference_cm"; }
    return nullptr;
}

bool isSkinToneWord(const std::string& w) {
    static const char* const k[] = {"pale", "fair", "light", "olive", "tan", "tanned", "bronze",
                                    "brown", "dark", "deep", "ebony", "porcelain", "alabaster"};
    return anyOf(w, k, static_cast<int>(sizeof(k) / sizeof(k[0])));
}

} // namespace

int parsePrompt(const char* prompt, af_spec* spec, PromptParse* out) {
    if (out) {
        *out = PromptParse();
    }
    if (!prompt || !spec) return 0;
    const std::vector<Word> words = tokenise(prompt);
    if (out) out->words = static_cast<int>(words.size());
    int matched = 0;

    /* Pending colour words: "red dress", "brown boots", "black hair". A colour adjective is
       remembered until a noun tells us which slot it belongs to; if no noun follows, it is applied
       to the garment, which is the most common intent ("a woman in red"). */
    float pendingColour[3] = {0, 0, 0};
    bool hasPending = false;
    /* Skin-tone and hair-length adjectives behave like colours: "dark hair", "olive skin",
       "long hair" all put the qualifier BEFORE the noun it qualifies, sometimes with a colour in
       between ("long dark hair"). They are held here and applied when the noun arrives. */
    int pendingStyle = -1;        /* af_hair_style, or -1 */
    float pendingMelanin = -1.0f; /* -1 = none */
    /* Explicit numeric height measurements take precedence over generic stature adjectives,
       regardless of their order in the prompt (for example, "175 cm tall"). */
    bool explicitHeight = false;
    bool tallAdjective = false;
    bool shortAdjective = false;
    /* A word can be consumed by a branch that is not the word's own noun branch: "68 cm waist"
       eats the noun "waist". A later number must not look back at a noun that is already spent,
       or "68 cm waist, 96 cm hips" would set the waist twice. */
    std::vector<bool> consumed(words.size(), false);
    bool leatherModifier = false, plateModifier = false, spaceModifier = false;
    bool romanModifier = false, vikingModifier = false, ballisticModifier = false;
    bool sawTshirt = false;   /* a T-shirt named in THIS prompt; "jeans" then completes it */
    bool sawSignatureOutfit = false; /* corset / biker / hellknight / cyborg beats generic jacket/armour/suit */
    for (const Word& w0 : words) {
        if (w0.text == "leather") leatherModifier = true;
        if (w0.text == "plate" || w0.text == "cuirass" || w0.text == "breastplate") plateModifier = true;
        if (w0.text == "space" || w0.text == "spacesuit" || w0.text == "astronaut") spaceModifier = true;
        if (w0.text == "roman" || w0.text == "rome" || w0.text == "centurion" || w0.text == "hoplite" || w0.text == "gladiator") romanModifier = true;
        if (w0.text == "viking" || w0.text == "nordic" || w0.text == "valkyrie" || w0.text == "barbarian") vikingModifier = true;
        if (w0.text == "ballistic" || w0.text == "sappenpanzer" || w0.text == "juggernaut" || w0.text == "trenchplate") ballisticModifier = true;
    }

    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& w = words[i].text;
        float rgb[3];

        /* ---- fabrics (checked first) ----
           A clothing-fabric word sets the garment's PBR response (roughness/metalness) from the donor's
           measured values, independent of colour or outfit. It is detected at the TOP of the loop so a
           same-word noun rule below cannot shadow it: "denim" is also the jeans keyword, so for it we set
           the material but do NOT consume the token -- letting it flow on to take its jeans-outfit role too
           ("denim trousers" reads as denim-finished jeans). Every other fabric is purely a material word and
           is consumed here. Moving this ahead of the noun rules changes nothing for cotton/silk/satin/latex
           (they have no competing meaning) and only ADDS the correct denim material where it was missing. */
        {
            float fr = 0.0f, fm = 0.0f;
            if (fabricValuesFor(w, &fr, &fm)) {
                spec->cloth_roughness = fr;
                spec->cloth_metalness = fm;
                record(out, w, "fabric", &matched);
                if (w != "denim") continue;   /* denim keeps its jeans-outfit role further down */
            }
        }

        /* ---- measurements: "<number> cm | m | mm | inch | ft" and "5 foot 9" ---- */
        if (isNumber(w)) {
            const float value = toFloat(w);
            const std::string next = (i + 1 < words.size()) ? words[i + 1].text : "";
            if (next == "cm" || next == "centimetre" || next == "centimetres" || next == "centimeter" ||
                next == "centimeters") {
                /* Two accepted word orders: "waist 68 cm" (noun first) and "68 cm waist" (number
                   first). People write both, so both resolve to the same field. A noun that has
                   already been spent by an earlier number is not looked at again. */
                const std::string prev = (i > 0 && !consumed[i - 1]) ? words[i - 1].text : "";
                const std::string after = (i + 2 < words.size()) ? words[i + 2].text : "";
                if (const char* field = setBodyCm(spec, prev, value)) {
                    record(out, w + " cm", field, &matched);
                    i += 1;
                    continue;
                }
                if (const char* field = setBodyCm(spec, after, value)) {
                    consumed[i + 2] = true;
                    record(out, w + " cm " + after, field, &matched);
                    i += 2;
                    continue;
                }
                /* A bare "<n> cm" is a height. */
                spec->height_m = value * 0.01f;
                explicitHeight = true;
                record(out, w + " cm", "height_m", &matched);
                i += 1;
                continue;
            }
            if (next == "m" || next == "metre" || next == "metres" || next == "meter" || next == "meters") {
                if (value > 1.0f && value < 2.4f) {
                    spec->height_m = value;
                    explicitHeight = true;
                    record(out, w + " m", "height_m", &matched);
                }
                i += 1;
                continue;
            }
            if (next == "ft" || next == "foot" || next == "feet") {
                const float feet = value;
                float inches = 0.0f;
                if (i + 3 < words.size() && isNumber(words[i + 2].text) &&
                    (words[i + 3].text == "in" || words[i + 3].text == "inch" || words[i + 3].text == "inches")) {
                    inches = toFloat(words[i + 2].text);
                    i += 2;
                }
                spec->height_m = feet * 0.3048f + inches * 0.0254f;
                explicitHeight = true;
                record(out, w + " ft", "height_m", &matched);
                i += 1;
                continue;
            }
            /* "<number>-year-old" / "aged 34" */
            const std::string prev = (i > 0) ? words[i - 1].text : "";
            if (prev == "aged" || prev == "age") {
                spec->age_years = value;
                record(out, w, "age_years", &matched);
                continue;
            }
            if (value >= 16.0f && value <= 70.0f && next.rfind("year", 0) == 0) {
                spec->age_years = value;
                record(out, w + "-year-old", "age_years", &matched);
                i += 1;
                continue;
            }
            continue;
        }

        /* ---- sex ---- */
        static const char* const kMale[] = {"man", "male", "boy", "gentleman", "guy", "he", "his"};
        static const char* const kFemale[] = {"woman", "female", "girl", "lady", "she", "her"};
        if (anyOf(w, kMale, 7)) { spec->sex = AF_SEX_MALE; record(out, w, "sex", &matched); continue; }
        if (anyOf(w, kFemale, 6)) { spec->sex = AF_SEX_FEMALE; record(out, w, "sex", &matched); continue; }

        /* ---- build ---- */
        static const char* const kSlim[] = {"slim", "skinny", "thin", "lean", "slender", "petite", "lithe"};
        static const char* const kAthletic[] = {"athletic", "fit", "toned", "sporty", "swimmer"};
        static const char* const kMuscular[] = {"muscular", "buff", "ripped", "jacked", "bodybuilder", "strongman"};
        static const char* const kHeavy[] = {"heavy", "stocky", "chubby", "plump", "overweight", "burly"};
        static const char* const kAverage[] = {"average", "normal", "medium", "regular"};
        if (anyOf(w, kSlim, 7)) { spec->build = AF_BUILD_SLIM; spec->body_fat = 0.14f; spec->muscle = 0.35f; record(out, w, "build", &matched); continue; }
        if (anyOf(w, kAthletic, 5)) { spec->build = AF_BUILD_ATHLETIC; spec->muscle = 0.60f; spec->body_fat = 0.18f; record(out, w, "build", &matched); continue; }
        if (anyOf(w, kMuscular, 6)) { spec->build = AF_BUILD_MUSCULAR; spec->muscle = 0.85f; spec->body_fat = 0.16f; record(out, w, "build", &matched); continue; }
        if (anyOf(w, kHeavy, 6)) { spec->build = AF_BUILD_HEAVY; spec->body_fat = 0.42f; record(out, w, "build", &matched); continue; }
        if (w == "curvy") { spec->build = AF_BUILD_CURVY; spec->body_fat = 0.27f; record(out, w, "build", &matched); continue; }
        const std::string nextWord = (i + 1 < words.size()) ? words[i + 1].text : "";
        const bool mediumHairQualifier =
            w == "medium" &&
            (isHairWord(nextWord) ||
             (isSkinToneWord(nextWord) && i + 2 < words.size() && isHairWord(words[i + 2].text)));
        if (anyOf(w, kAverage, 4) && !mediumHairQualifier) {
            spec->build = AF_BUILD_AVERAGE;
            record(out, w, "build", &matched);
            continue;
        }

        /* ---- stature adjectives ---- */
        if (w == "tall") {
            tallAdjective = true;
            continue;
        }
        if (w == "short" && (i + 1 >= words.size() || !isHairWord(words[i + 1].text))) {
            shortAdjective = true;
            continue;
        }

        /* ---- age adjectives ---- */
        if (w == "young") { spec->age_years = 22.0f; record(out, w, "age_years", &matched); continue; }
        if (w == "teen" || w == "teenage") { spec->age_years = 17.0f; record(out, w, "age_years", &matched); continue; }
        if (w == "middle" && i + 1 < words.size() && words[i + 1].text.rfind("aged", 0) == 0) { spec->age_years = 45.0f; record(out, "middle-aged", "age_years", &matched); i += 1; continue; }
        if (w == "old" || w == "elderly" || w == "senior") { spec->age_years = 66.0f; record(out, w, "age_years", &matched); continue; }

        /* ---- hair ---- */
        /* Length adjectives held for the next hair noun. */
        if (w == "long" || w == "waist" || w == "flowing") { pendingStyle = AF_HAIR_LONG; continue; }
        if (w == "short") { pendingStyle = AF_HAIR_SHORT; continue; }
        if (w == "medium" || w == "shoulder-length" || w == "shoulder") { pendingStyle = AF_HAIR_MEDIUM; continue; }

        if (isHairWord(w)) {
            static const char* const kBald[] = {"bald", "shaved"};
            static const char* const kBuzz[] = {"buzz", "buzzcut"};
            static const char* const kBraids[] = {"braid", "braids", "locks", "dreadlocks"};
            if (anyOf(w, kBald, 2)) spec->hair_style = AF_HAIR_NONE;
            else if (anyOf(w, kBuzz, 2)) spec->hair_style = AF_HAIR_BUZZ;
            else if (w == "ponytail") spec->hair_style = AF_HAIR_PONYTAIL;
            else if (w == "bun") spec->hair_style = AF_HAIR_BUN;
            else if (w == "afro") spec->hair_style = AF_HAIR_AFRO;
            else if (w == "mohawk") spec->hair_style = AF_HAIR_MOHAWK;
            else if (w == "bob") spec->hair_style = AF_HAIR_BOB;
            else if (w == "bangs" || w == "fringe") spec->hair_style = AF_HAIR_BANGS;
            else if (w == "curls") spec->hair_style = AF_HAIR_CURLY;
            else if (w == "undercut" || w == "sidecut") spec->hair_style = AF_HAIR_UNDERCUT;
            else if (w == "pigtails" || w == "pigtail" || w == "twintails") spec->hair_style = AF_HAIR_PIGTAILS;
            else if (anyOf(w, kBraids, 4)) spec->hair_style = AF_HAIR_BRAIDS;
            else if (pendingStyle >= 0) {
                spec->hair_style = pendingStyle;
            }
            /* "dark hair" is a hair colour; "dark skin" is a skin tone. The qualifier decides. */
            if (pendingMelanin >= 0.0f) {
                if (spec->hair_tone[0] == 0.0f) {
                    /* A base colour, like every other entry of the colour table: fair hair for a
                       "light" qualifier through brown to near-black for "dark". The old value was a
                       neutral grey (0.12 for "dark hair"), which only looked dark because the
                       renderer multiplied it by the default hair colour. */
                    const float t = std::pow(std::fmin(1.0f, std::fmax(0.0f, pendingMelanin)), 0.6f);
                    spec->hair_tone[0] = 0.60f + (0.022f - 0.60f) * t;
                    spec->hair_tone[1] = 0.45f + (0.016f - 0.45f) * t;
                    spec->hair_tone[2] = 0.24f + (0.012f - 0.24f) * t;
                }
                pendingMelanin = -1.0f;
            }
            pendingStyle = -1;
            if (hasPending) {
                spec->hair_tone[0] = pendingColour[0];
                spec->hair_tone[1] = pendingColour[1];
                spec->hair_tone[2] = pendingColour[2];
                /* Very dark hair words map onto the melanin scale too, so a "black-haired"
                   avatar gets the right ear/shadow response as well as the right card colour. */
                if (pendingColour[0] < 0.05f && pendingColour[1] < 0.05f) spec->skin_melanin = std::fmax(spec->skin_melanin, 0.55f);
                hasPending = false;
            }
            record(out, w, "hair_style", &matched);
            continue;
        }
        /* "long"/"short" immediately before hair are consumed above; also accept "long hair" as
           two words in the other order. */
        if ((w == "long" || w == "shoulder-length") && i + 1 < words.size() && isHairWord(words[i + 1].text)) {
            spec->hair_style = (w == "long") ? AF_HAIR_LONG : AF_HAIR_MEDIUM;
            record(out, w + " hair", "hair_style", &matched);
            continue;
        }

        /* ---- skin / hair tone modifiers ---- */
        if (isSkinToneWord(w)) {
            static const char* const kPale[] = {"pale", "fair", "porcelain", "alabaster", "light"};
            static const char* const kOlive[] = {"olive"};
            static const char* const kTan[] = {"tan", "tanned", "bronze"};
            static const char* const kBrown[] = {"brown"};
            static const char* const kDeep[] = {"dark", "deep", "ebony"};
            float melanin = 0.35f;
            if (anyOf(w, kPale, 5)) melanin = 0.12f;
            else if (anyOf(w, kOlive, 1)) melanin = 0.38f;
            else if (anyOf(w, kTan, 3)) melanin = 0.50f;
            else if (anyOf(w, kBrown, 1)) melanin = 0.66f;
            else if (anyOf(w, kDeep, 3)) melanin = 0.88f;
            /* Applied now unless the very next word is a noun that claims it. */
            const std::string next = (i + 1 < words.size()) ? words[i + 1].text : "";
            if (isHairWord(next)) {
                pendingMelanin = melanin;      /* "dark hair" -> hair colour, not skin       */
            } else {
                spec->skin_melanin = melanin;
                record(out, w, "skin_melanin", &matched);
            }
            continue;
        }
        if (w == "skin" && pendingMelanin >= 0.0f) {
            spec->skin_melanin = pendingMelanin;
            pendingMelanin = -1.0f;
            record(out, "skin tone", "skin_melanin", &matched);
            continue;
        }

        /* ---- clothing, footwear and equipment ---- */
        static const char* const kBare[] = {"nude", "naked", "bare", "unclothed"};
        static const char* const kTshirt[] = {"tshirt", "t-shirt", "tee", "shirt"};
        static const char* const kAthleticWear[] = {"sportswear", "athletic", "gym", "running"};
        static const char* const kDress[] = {"dress", "gown"};
        static const char* const kSuit[] = {"suit", "tuxedo", "business"};
        static const char* const kJeans[] = {"jeans", "denim"};
        static const char* const kJacket[] = {"jacket", "hoodie", "sweater"};
        static const char* const kPlate[] = {"armour", "armor", "plate", "cuirass", "knight", "knightly", "breastplate"};
        static const char* const kLeather[] = {"leather", "ranger", "rogue"};
        static const char* const kSuit7[] = {"spacesuit", "space", "astronaut", "hazmat", "exosuit"};
        static const char* const kCoat[] = {"coat", "trench", "overcoat", "cloak"};
        static const char* const kCorset[] = {"corset", "bustier"};
        static const char* const kLaceLingerie[] = {"lingerie", "bodysuit", "babydoll", "teddy"};
        static const char* const kFishnetGoth[] = {"fishnet", "fishnets"};
        static const char* const kBikerGoth[] = {"biker", "goth", "punk"};
        static const char* const kHellknight[] = {"hellknight", "darkplate", "demonic", "warlord"};
        static const char* const kCyborg[] = {"cyborg", "cybernetic", "android", "synth", "gynoid", "borg"};
        static const char* const kHarley[] = {"harley", "jester", "harlequin"};
        static const char* const kDevil[] = {"devil", "succubus"};
        static const char* const kRoman[] = {"roman", "rome", "centurion", "hoplite", "gladiator", "legionary"};
        static const char* const kViking[] = {"viking", "valkyrie", "nordic", "barbarian"};
        static const char* const kGothicDoll[] = {"doll", "lolita", "porcelain-doll"};
        static const char* const kBunny[] = {"bunny", "playboy"};
        static const char* const kNurse[] = {"nurse", "medic"};
        static const char* const kTrenchArmor[] = {"sappenpanzer", "ballistic", "juggernaut", "trenchplate"};
        static const char* const kGoddess[] = {"goddess", "pareo", "siren"};
        static const char* const kHarness[] = {"harness", "straps", "bondage"};
        static const char* const kDarkValkyrie[] = {"valkyrie", "darkvalkyrie", "warmaiden"};
        static const char* const kBoots[] = {"boots", "boot"};
        static const char* const kSneakers[] = {"sneakers", "sneaker", "trainers", "shoes", "shoe", "runners"};
        static const char* const kHeels[] = {"heels", "stilettos", "high-heels"};
        static const char* const kSabatons[] = {"sabatons", "sabaton", "greaves"};

        if (anyOf(w, kBare, 4)) { spec->outfit = AF_OUTFIT_NONE; spec->footwear = AF_FOOTWEAR_NONE; record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kHarley, 3)) {
            spec->outfit = AF_OUTFIT_HARLEY_JESTER;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kDevil, 2)) {
            spec->outfit = AF_OUTFIT_DEVIL_SUCCUBUS;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = (spec->sex == AF_SEX_MALE) ? AF_FOOTWEAR_BOOT : AF_FOOTWEAR_HEEL;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kRoman, 6)) {
            spec->outfit = AF_OUTFIT_ROMAN_CENTURION;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kViking, 4)) {
            spec->outfit = AF_OUTFIT_VIKING_FUR;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kGothicDoll, 3)) {
            spec->outfit = AF_OUTFIT_GOTHIC_DOLL;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kBunny, 2)) {
            spec->outfit = AF_OUTFIT_BUNNY_CLUB;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = (spec->sex == AF_SEX_MALE) ? AF_FOOTWEAR_BOOT : AF_FOOTWEAR_HEEL;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kNurse, 2)) {
            spec->outfit = AF_OUTFIT_LATEX_NURSE;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = (spec->sex == AF_SEX_MALE) ? AF_FOOTWEAR_BOOT : AF_FOOTWEAR_HEEL;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kTrenchArmor, 4)) {
            spec->outfit = AF_OUTFIT_TRENCH_ARMOR;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_SABATON;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kGoddess, 3)) {
            spec->outfit = AF_OUTFIT_SILK_GODDESS;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE && spec->sex != AF_SEX_MALE) spec->footwear = AF_FOOTWEAR_HEEL;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kHarness, 3)) {
            spec->outfit = AF_OUTFIT_BODY_HARNESS;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kDarkValkyrie, 3)) {
            spec->outfit = AF_OUTFIT_DARK_VALKYRIE;
            sawSignatureOutfit = true;
            if (spec->footwear == AF_FOOTWEAR_NONE) {
                spec->footwear = (spec->sex == AF_SEX_MALE) ? AF_FOOTWEAR_SABATON : AF_FOOTWEAR_HEEL;
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kCorset, 2)) {
            if (!sawSignatureOutfit) {
                spec->outfit = AF_OUTFIT_CORSET;
                sawSignatureOutfit = true;
                if (spec->footwear == AF_FOOTWEAR_NONE && spec->sex != AF_SEX_MALE) spec->footwear = AF_FOOTWEAR_HEEL;
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kLaceLingerie, 4)) {
            if (!sawSignatureOutfit) {
                spec->outfit = AF_OUTFIT_LACE_LINGERIE;
                sawSignatureOutfit = true;
                if (spec->footwear == AF_FOOTWEAR_NONE && spec->sex != AF_SEX_MALE) spec->footwear = AF_FOOTWEAR_HEEL;
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kFishnetGoth, 2)) {
            if (!sawSignatureOutfit) {
                spec->outfit = AF_OUTFIT_FISHNET_GOTH;
                sawSignatureOutfit = true;
                spec->footwear = AF_FOOTWEAR_BOOT;
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kBikerGoth, 3)) {
            if (w == "biker" || !sawSignatureOutfit) {
                spec->outfit = AF_OUTFIT_BIKER_GOTH;
                spec->footwear = AF_FOOTWEAR_BOOT;
            }
            sawSignatureOutfit = true;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kHellknight, 4)) {
            spec->outfit = AF_OUTFIT_HELLKNIGHT;
            sawSignatureOutfit = true;
            spec->footwear = AF_FOOTWEAR_SABATON;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kCyborg, 6)) {
            spec->outfit = AF_OUTFIT_CYBORG;
            sawSignatureOutfit = true;
            spec->footwear = AF_FOOTWEAR_BOOT;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kAthleticWear, 4)) { spec->outfit = AF_OUTFIT_ATHLETIC; record(out, w, "outfit", &matched); continue; }
        if (w == "swimwear" || w == "swimsuit" || w == "bikini") { spec->outfit = AF_OUTFIT_SWIMWEAR; record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kTshirt, 4)) { if (!sawSignatureOutfit) { spec->outfit = AF_OUTFIT_TSHIRT; sawTshirt = true; } record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kDress, 2)) { if (!sawSignatureOutfit) spec->outfit = AF_OUTFIT_DRESS; record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kSuit, 3)) { if (!sawSignatureOutfit) { spec->outfit = AF_OUTFIT_SUIT; spec->footwear = AF_FOOTWEAR_BOOT; } record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kJeans, 2)) {
            /* "t-shirt and jeans" is a T-shirt worn with jeans, which is what AF_OUTFIT_TSHIRT builds.
               It used to become the jacket outfit, because "jeans" came last and the T-shirt outfit
               had no trousers at all. */
            if (!sawTshirt && !sawSignatureOutfit) spec->outfit = AF_OUTFIT_JEANS_JACKET;
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kJacket, 3)) { if (!sawSignatureOutfit) spec->outfit = AF_OUTFIT_JEANS_JACKET; record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kLeather, 3)) { if (!sawSignatureOutfit) { spec->outfit = AF_OUTFIT_ARMOR_LEATHER; spec->footwear = AF_FOOTWEAR_BOOT; } record(out, w, "outfit", &matched); continue; }
        if (anyOf(w, kPlate, 6)) {
            /* "leather armour" is leather armour: a material modifier anywhere in the prompt
               overrides the generic noun, because users write the material first. */
            if (!sawSignatureOutfit) {
                if (romanModifier) {
                    spec->outfit = AF_OUTFIT_ROMAN_CENTURION;
                    spec->footwear = AF_FOOTWEAR_BOOT;
                } else if (vikingModifier) {
                    spec->outfit = AF_OUTFIT_VIKING_FUR;
                    spec->footwear = AF_FOOTWEAR_BOOT;
                } else if (ballisticModifier) {
                    spec->outfit = AF_OUTFIT_TRENCH_ARMOR;
                    spec->footwear = AF_FOOTWEAR_SABATON;
                } else {
                    spec->outfit = (leatherModifier && !plateModifier) ? AF_OUTFIT_ARMOR_LEATHER : AF_OUTFIT_ARMOR_PLATE;
                    spec->footwear = (spec->outfit == AF_OUTFIT_ARMOR_LEATHER) ? AF_FOOTWEAR_BOOT : AF_FOOTWEAR_SABATON;
                }
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kSuit7, 5) || (spaceModifier && (w == "suit" || w == "armour" || w == "armor"))) {
            spec->outfit = AF_OUTFIT_SPACESUIT; record(out, w, "outfit", &matched); continue;
        }
        if (anyOf(w, kCoat, 4)) {
            if (!sawSignatureOutfit) {
                if (w == "trench" && ballisticModifier) {
                    spec->outfit = AF_OUTFIT_TRENCH_ARMOR;
                    spec->footwear = AF_FOOTWEAR_SABATON;
                    sawSignatureOutfit = true;
                } else {
                    spec->outfit = AF_OUTFIT_COAT;
                }
            }
            record(out, w, "outfit", &matched);
            continue;
        }
        if (anyOf(w, kBoots, 2)) { spec->footwear = AF_FOOTWEAR_BOOT; record(out, w, "footwear", &matched); continue; }
        if (anyOf(w, kSneakers, 6)) { spec->footwear = AF_FOOTWEAR_SNEAKER; record(out, w, "footwear", &matched); continue; }
        if (anyOf(w, kHeels, 3)) { spec->footwear = AF_FOOTWEAR_HEEL; record(out, w, "footwear", &matched); continue; }
        if (anyOf(w, kSabatons, 3)) { spec->footwear = AF_FOOTWEAR_SABATON; record(out, w, "footwear", &matched); continue; }

        /* ---- colours ---- */
        /* Hyphenated eye adjectives reach this loop as ONE token ("green-eyed"), because isWordChar
           keeps internal hyphens (it must, to recognise "t-shirt"). Catch "<colour>-eyed" up front and
           route the colour straight to the iris; the space-separated "<colour> eye(s)" form is handled
           inside the colour branch below. */
        if (w.size() > 5 && w.compare(w.size() - 5, 5, "-eyed") == 0) {
            const std::string stem = w.substr(0, w.size() - 5);
            float hrgb[3];
            if (colourFor(stem, hrgb)) {
                float iris[3];
                if (!eyeColourFor(stem, iris)) {
                    iris[0] = std::fmin(0.85f, hrgb[0] * 1.15f + 0.04f);
                    iris[1] = std::fmin(0.85f, hrgb[1] * 1.15f + 0.04f);
                    iris[2] = std::fmin(0.85f, hrgb[2] * 1.15f + 0.04f);
                }
                spec->eye_tone[0] = iris[0];
                spec->eye_tone[1] = iris[1];
                spec->eye_tone[2] = iris[2];
                record(out, w, "eye_tone", &matched);
                continue;
            }
        }

        /* ---- colours ---- */
        if (colourFor(w, rgb)) {
            /* "<colour> eye(s)" / "<colour>-eyed" sets the IRIS colour, never the garment. Handled
               here (not by the pending-colour noun mechanism) because eyes are not a wardrobe slot.
               Without this branch "blue eyes" dyed the clothing blue and left eye_tone at zero. */
            const std::string eyeNext = (i + 1 < words.size()) ? words[i + 1].text : std::string();
            if (isEyeWord(eyeNext)) {
                float iris[3];
                if (!eyeColourFor(w, iris)) {
                    /* Arbitrary colour word: lift the generic paint reflectance into a plausible iris
                       range so e.g. "teal eyes" still yields a believable result. */
                    iris[0] = std::fmin(0.85f, rgb[0] * 1.15f + 0.04f);
                    iris[1] = std::fmin(0.85f, rgb[1] * 1.15f + 0.04f);
                    iris[2] = std::fmin(0.85f, rgb[2] * 1.15f + 0.04f);
                }
                spec->eye_tone[0] = iris[0];
                spec->eye_tone[1] = iris[1];
                spec->eye_tone[2] = iris[2];
                record(out, w + " eyes", "eye_tone", &matched);
                continue;   /* the following 'eye(s)' token is intentionally left unmatched */
            }
            pendingColour[0] = rgb[0];
            pendingColour[1] = rgb[1];
            pendingColour[2] = rgb[2];
            hasPending = true;
            /* If the colour is followed by a noun it applies to, that is handled by the noun's
               branch on the next iteration. If it is the last word, it belongs to the garment. */
            if (i + 1 >= words.size() || (!isGarmentWord(words[i + 1].text) && !isHairWord(words[i + 1].text))) {
                if (spec->gear_tone[0] == 0.0f && (spec->outfit == AF_OUTFIT_ARMOR_PLATE ||
                                                   spec->outfit == AF_OUTFIT_ARMOR_LEATHER ||
                                                   spec->outfit == AF_OUTFIT_SPACESUIT)) {
                    spec->gear_tone[0] = pendingColour[0];
                    spec->gear_tone[1] = pendingColour[1];
                    spec->gear_tone[2] = pendingColour[2];
                    record(out, w, "gear_tone", &matched);
                } else {
                    spec->cloth_tone[0] = pendingColour[0];
                    spec->cloth_tone[1] = pendingColour[1];
                    spec->cloth_tone[2] = pendingColour[2];
                    record(out, w, "cloth_tone", &matched);
                }
                hasPending = false;
            }
            continue;
        }
        if (isGarmentWord(w) && hasPending) {
            spec->cloth_tone[0] = pendingColour[0];
            spec->cloth_tone[1] = pendingColour[1];
            spec->cloth_tone[2] = pendingColour[2];
            record(out, w, "cloth_tone", &matched);
            hasPending = false;
            continue;
        }
    }

    /*
     * Second pass: colours that belong to a noun which the first pass consumed early (the outfit
     * branches run before the colour nouns do, so "white coat" would otherwise lose its colour).
     * The rule is the same one a reader uses: a colour adjective belongs to the nearest following
     * noun, and hair and skin take their colour from the hair/skin rules above.
     */
    for (size_t i = 0; i < words.size(); ++i) {
        float rgb[3];
        if (!colourFor(words[i].text, rgb)) continue;
        for (size_t k = i + 1; k < words.size() && k <= i + 3; ++k) {
            const std::string& noun = words[k].text;
            if (isHairWord(noun) || noun == "skin" || isSkinToneWord(noun)) break;   /* not ours */
            static const char* const kFoot[] = {"boots", "boot", "sneakers", "sneaker", "shoes",
                                                "shoe", "heels", "trainers", "sabatons", "sabaton"};
            static const char* const kArmour[] = {"armour", "armor", "plate", "cuirass", "spacesuit",
                                                  "helmet", "gauntlets", "exosuit"};
            if (anyOf(noun, kFoot, 10)) {
                spec->gear_tone[0] = rgb[0]; spec->gear_tone[1] = rgb[1]; spec->gear_tone[2] = rgb[2];
                record(out, words[i].text + " " + noun, "gear_tone", &matched);
                break;
            }
            if (anyOf(noun, kArmour, 8)) {
                spec->gear_tone[0] = rgb[0]; spec->gear_tone[1] = rgb[1]; spec->gear_tone[2] = rgb[2];
                record(out, words[i].text + " " + noun, "gear_tone", &matched);
                break;
            }
            if (isGarmentWord(noun)) {
                spec->cloth_tone[0] = rgb[0]; spec->cloth_tone[1] = rgb[1]; spec->cloth_tone[2] = rgb[2];
                record(out, words[i].text + " " + noun, "cloth_tone", &matched);
                break;
            }
        }
    }

    /* Resolve stature adjectives after the whole prompt so sex order cannot affect defaults.
       Explicit numeric measurements always win, regardless of where "tall"/"short" appears. */
    if (!explicitHeight) {
        if (tallAdjective) {
            spec->height_m = (spec->sex == AF_SEX_FEMALE) ? 1.78f : 1.90f;
            record(out, "tall", "height_m", &matched);
        } else if (shortAdjective) {
            spec->height_m = (spec->sex == AF_SEX_FEMALE) ? 1.56f : 1.68f;
            record(out, "short", "height_m", &matched);
        }
    }

    if (matched > 0) {
        /* Keep the numeric ranges inside the ABI's documented domain: the parser is a user-facing
           input path, and a clamped spec is a usable avatar while an out-of-range one is a crash
           somewhere downstream. */
        if (spec->height_m != 0.0f) {
            if (spec->height_m < 1.40f) spec->height_m = 1.40f;
            if (spec->height_m > 2.20f) spec->height_m = 2.20f;
        }
        if (spec->age_years < 16.0f) spec->age_years = 16.0f;
        if (spec->age_years > 70.0f) spec->age_years = 70.0f;
        if (spec->body_fat < 0.05f) spec->body_fat = 0.05f;
        if (spec->body_fat > 0.60f) spec->body_fat = 0.60f;
        /* Zero the whole buffer first: snprintf stops at the NUL, so a shorter prompt parsed after
           a longer one would otherwise leave the previous prompt's tail in the struct and the same
           spec would not be byte-identical to one parsed from scratch. The ABI promises a spec is a
           value, not a view into history. */
        std::memset(spec->prompt, 0, sizeof(spec->prompt));
        std::snprintf(spec->prompt, sizeof(spec->prompt), "%s", prompt);
    }
    if (out) out->matched = matched;
    return matched;
}

bool promptLooksLikeAvatarRequest(const char* prompt, PromptParse* out) {
    if (!prompt) return false;
    PromptParse local;
    const std::vector<Word> words = tokenise(prompt);
    if (out) {
        out->words = static_cast<int>(words.size());
        out->matched = 0;
        out->tokenCount = 0;
    }
    static const char* const kAvatarWords[] = {"avatar", "character", "person", "figure", "woman",
                                               "man", "girl", "boy", "human", "body", "model"};
    for (const Word& w : words) {
        for (const char* k : kAvatarWords) {
            if (w.text == k) return true;
        }
        /* A prompt naming nothing but attributes ("athletic 1.8 m female") is still a request. */
        if (w.text == "female" || w.text == "male" || w.text == "athletic" || w.text == "slim") return true;
    }
    (void)local;
    return false;
}

} // namespace af
