#include "word_database.hpp"
#include <algorithm>
#include <cstring>
#include <random>

namespace WordDB {

static std::mt19937& rng() {
    static std::mt19937 gen(std::random_device{}());
    return gen;
}

// Tier 0: Level 1-2 (3-4 letters) - 662 unique words
static const char* const W_STARTER[] = {
    "aim", "air", "amp", "ant", "app", "arc", "ash", "ask", "axe", "bat",
    "bay", "bee", "bit", "box", "bug", "cap", "cog", "cup", "cut", "day",
    "dig", "dim", "dot", "dry", "due", "ear", "elm", "era", "eve", "fan",
    "far", "fin", "fit", "fix", "fly", "fog", "fox", "fun", "fur", "gap",
    "gas", "gem", "hex", "hit", "hop", "hub", "hug", "hum", "hut", "ice",
    "ink", "inn", "ion", "jam", "jar", "jaw", "jet", "joy", "jug", "key",
    "kit", "lab", "lag", "lap", "law", "lay", "lid", "lip", "log", "lot",
    "low", "mad", "map", "mat", "max", "mix", "mob", "mod", "mud", "mug",
    "nap", "net", "new", "nod", "oak", "oar", "odd", "off", "oil", "old",
    "one", "opt", "orb", "ore", "out", "owl", "own", "pad", "pan", "pat",
    "paw", "pay", "pen", "pet", "pie", "pin", "pit", "pod", "pop", "pot",
    "pro", "pry", "pub", "pun", "put", "rag", "ram", "ran", "rap", "rat",
    "raw", "ray", "red", "rib", "rid", "rig", "rim", "rip", "rob", "rod",
    "rot", "row", "rub", "rug", "rum", "run", "rut", "sad", "sag", "sap",
    "sat", "saw", "say", "sea", "set", "sew", "shy", "sip", "sir", "sit",
    "six", "ski", "sky", "sly", "sob", "sod", "son", "sow", "soy", "spa",
    "spy", "sub", "sum", "sun", "tab", "tag", "tan", "tap", "tar", "tax",
    "tea", "ten", "tie", "tin", "tip", "toe", "ton", "top", "tow", "toy",
    "try", "tub", "tug", "two", "urn", "use", "van", "vat", "vet", "vex",
    "via", "vow", "wad", "wag", "war", "wax", "way", "web", "wed", "wet",
    "who", "why", "wig", "win", "wit", "woe", "wok", "won", "woo", "wow",
    "yak", "yam", "yap", "yaw", "yea", "yes", "yet", "yew", "yin", "yob",
    "zap", "zen", "zig", "zip", "zoo", "able", "acid", "also", "apex", "area",
    "atom", "aura", "axis", "ball", "base", "beam", "bear", "beat", "beer", "bell",
    "belt", "best", "bike", "bird", "blue", "boat", "body", "bold", "bolt", "book",
    "boot", "both", "boys", "busy", "byte", "call", "calm", "card", "care", "case",
    "cash", "chat", "chef", "chip", "city", "club", "coal", "coat", "code", "coin",
    "cold", "come", "cool", "core", "cost", "crab", "crew", "crop", "dark", "dash",
    "data", "date", "deal", "deck", "deep", "deer", "desk", "dish", "disk", "dock",
    "doom", "door", "drag", "drop", "drum", "duck", "dune", "dust", "each", "earn",
    "east", "echo", "edge", "else", "even", "ever", "exit", "face", "fact", "fail",
    "fair", "fall", "fast", "fate", "fear", "feed", "feel", "feet", "fell", "felt",
    "fern", "file", "fill", "film", "find", "fine", "fire", "firm", "fish", "five",
    "flag", "flat", "flow", "flux", "fold", "food", "fool", "foot", "form", "fort",
    "free", "frog", "from", "fuel", "full", "game", "gate", "gear", "gift", "giga",
    "girl", "glow", "goal", "goat", "gold", "golf", "good", "grid", "grin", "grow",
    "hair", "half", "halo", "hand", "hang", "hard", "harm", "harp", "haul", "hawk",
    "head", "heal", "hear", "heat", "heel", "hell", "help", "herb", "here", "hero",
    "high", "hill", "hire", "hold", "hole", "home", "hope", "horn", "host", "hour",
    "hull", "hunt", "idea", "inch", "iron", "item", "jazz", "join", "joke", "jump",
    "just", "kick", "kill", "kind", "king", "knee", "knew", "know", "lack", "lady",
    "lake", "lamp", "land", "last", "late", "lead", "leaf", "left", "less", "life",
    "like", "line", "link", "lion", "list", "live", "load", "loan", "lock", "long",
    "look", "loss", "love", "make", "male", "mark", "mass", "meal", "mean", "meat",
    "meet", "mega", "melt", "menu", "milk", "mill", "mind", "miss", "mist", "moon",
    "more", "moss", "move", "much", "must", "name", "nano", "near", "neck", "need",
    "neon", "news", "next", "nice", "nine", "node", "none", "nose", "note", "nova",
    "okay", "once", "only", "open", "oral", "over", "pace", "page", "pain", "pair",
    "park", "part", "pass", "past", "path", "peak", "pear", "pick", "pine", "ping",
    "pink", "plan", "play", "plot", "plus", "pond", "poor", "port", "pull", "pure",
    "push", "quit", "race", "rail", "rain", "rank", "rate", "read", "real", "rear",
    "reef", "rely", "rest", "rice", "rich", "ride", "rift", "ring", "rise", "risk",
    "road", "rock", "role", "roll", "roof", "room", "root", "rope", "rose", "ruby",
    "rule", "rush", "safe", "sail", "sale", "salt", "sand", "scan", "seal", "seat",
    "seed", "seek", "sell", "ship", "shut", "sick", "side", "sign", "silk", "sing",
    "sink", "site", "size", "skin", "slow", "snow", "soft", "soil", "sold", "some",
    "song", "soon", "sort", "soul", "soup", "sour", "spin", "spot", "star", "stay",
    "step", "stop", "such", "suit", "swim", "sync", "take", "talk", "tall", "tank",
    "task", "team", "tech", "tell", "temp", "term", "test", "text", "than", "that",
    "them", "then", "they", "thin", "this", "tide", "time", "tiny", "tire", "told",
    "tone", "tool", "tour", "town", "tree", "trip", "true", "tune", "turn", "twin",
    "type", "ugly", "undo", "unit", "upon", "urge", "used", "user", "vast", "very",
    "view", "void", "vote", "wage", "wait", "walk", "wall", "want", "ward", "warm",
    "warn", "warp", "wash", "wave", "wear", "week", "well", "went", "were", "west",
    "what", "when", "wide", "wife", "will", "wind", "wine", "wing", "wire", "wise",
    "wish", "with", "wolf", "wood", "word", "work", "yard", "year", "your", "zeal",
    "zero", "zoom",
};

// Tier 1: Level 3-4 (5 letters) - 450 unique words
static const char* const W_EASY[] = {
    "about", "above", "abuse", "actor", "acute", "admit", "adopt", "adult", "after", "again",
    "agent", "agree", "ahead", "alarm", "album", "alert", "alien", "alike", "alive", "allow",
    "alone", "along", "alpha", "alter", "amber", "angle", "angry", "apart", "apple", "apply",
    "arena", "argon", "argue", "arise", "armor", "array", "aside", "asset", "audio", "avoid",
    "award", "aware", "badly", "baker", "bases", "basic", "beast", "begin", "being", "below",
    "bench", "birth", "black", "blade", "blame", "blast", "blind", "block", "blood", "board",
    "boost", "bound", "brain", "brand", "brave", "bread", "break", "breed", "brief", "bring",
    "broad", "brook", "brown", "brush", "build", "buyer", "cable", "camel", "candy", "cargo",
    "carry", "catch", "cause", "chain", "chair", "chaos", "charm", "chart", "chase", "cheap",
    "check", "chest", "chief", "child", "chill", "china", "chose", "claim", "class", "clean",
    "clear", "click", "climb", "clock", "close", "cloud", "coach", "coast", "color", "comet",
    "could", "court", "cover", "craft", "crash", "crazy", "cream", "cross", "crush", "curve",
    "cyber", "cycle", "daily", "dance", "dated", "dealt", "death", "delay", "delta", "dense",
    "diary", "dirty", "doubt", "drama", "dress", "drift", "drink", "drive", "early", "earth",
    "eight", "elect", "ember", "empty", "enemy", "enjoy", "enter", "entry", "equal", "error",
    "event", "every", "exact", "exist", "extra", "faith", "false", "fault", "fence", "field",
    "fifth", "fifty", "fight", "final", "first", "fixed", "flame", "flare", "flash", "fleet",
    "floor", "fluid", "focus", "force", "forth", "forty", "forum", "found", "frame", "frank",
    "fraud", "fresh", "front", "frost", "fruit", "gamma", "glass", "globe", "going", "grace",
    "grade", "grand", "grant", "grass", "great", "green", "gross", "group", "grown", "guard",
    "guest", "guide", "happy", "heart", "heavy", "hello", "hence", "honor", "horse", "hotel",
    "house", "human", "ideal", "image", "imply", "index", "inner", "input", "issue", "ivory",
    "japan", "jelly", "joint", "juice", "known", "labor", "large", "laser", "laugh", "learn",
    "leave", "legal", "lemon", "level", "light", "limit", "local", "logic", "loose", "lunar",
    "macro", "magic", "major", "metal", "micro", "might", "minor", "model", "money", "motor",
    "mouth", "moved", "music", "needs", "never", "night", "noble", "north", "occur", "ocean",
    "offer", "often", "omega", "orbit", "order", "other", "ought", "outer", "owner", "party",
    "phone", "piece", "pilot", "pixel", "place", "plant", "point", "power", "price", "prime",
    "probe", "proud", "pulse", "queen", "quest", "quick", "quite", "radar", "radio", "raise",
    "range", "rapid", "ratio", "reach", "react", "ready", "refer", "relax", "reply", "right",
    "river", "robot", "rough", "round", "royal", "scale", "scene", "scout", "sense", "serve",
    "seven", "shall", "shape", "share", "sharp", "sheet", "shelf", "shell", "shift", "shine",
    "shirt", "shock", "shoot", "shore", "short", "shown", "sight", "sigma", "silly", "since",
    "sixth", "sixty", "skill", "sleep", "slide", "small", "smart", "smile", "smoke", "snake",
    "solar", "solid", "sonic", "sound", "space", "spark", "speak", "speed", "spell", "spend",
    "staff", "stage", "stand", "stars", "start", "state", "steam", "steel", "stick", "still",
    "stone", "stood", "store", "storm", "story", "strip", "study", "stuff", "style", "sugar",
    "super", "surge", "sweet", "swift", "sword", "table", "taste", "terms", "thank", "their",
    "there", "these", "theta", "thick", "thing", "think", "third", "those", "three", "throw",
    "thumb", "today", "torch", "tough", "tower", "track", "trade", "trail", "train", "trash",
    "treat", "trial", "tribe", "trick", "truck", "truly", "trust", "truth", "turbo", "twice",
    "twins", "ultra", "under", "union", "until", "upper", "upset", "urban", "usage", "usual",
    "vague", "valid", "value", "valve", "vault", "venom", "verse", "video", "villa", "visit",
    "vocal", "voice", "watch", "water", "weigh", "where", "which", "while", "white", "whole",
    "woman", "world", "worry", "worse", "worth", "would", "write", "wrong", "xenon", "young",
};

// Tier 2: Level 5-7 (6 letters) - 454 unique words
static const char* const W_MEDIUM[] = {
    "access", "accuse", "action", "active", "actual", "admire", "advice", "affair", "affect", "afford",
    "agency", "agenda", "almost", "always", "anchor", "animal", "annual", "answer", "appeal", "appear",
    "arcade", "around", "arrive", "artist", "assume", "atomic", "attack", "attend", "aurora", "battle",
    "beacon", "beauty", "become", "behave", "belief", "belong", "beyond", "binary", "bitter", "borrow",
    "bottom", "branch", "bridge", "bright", "bronze", "button", "camera", "candle", "cannon", "canyon",
    "carbon", "career", "castle", "cattle", "center", "change", "charge", "choice", "choose", "church",
    "cipher", "cities", "clause", "clever", "client", "clinic", "closer", "coffee", "coming", "common",
    "copper", "cosmic", "cosmos", "cursor", "damage", "danger", "decade", "decide", "decode", "defeat",
    "defend", "define", "degree", "demand", "denial", "dental", "depend", "desert", "design", "desire",
    "detail", "detect", "device", "devote", "dining", "dinner", "direct", "divide", "doctor", "domain",
    "double", "dragon", "during", "dynamo", "effort", "either", "empire", "enable", "encode", "energy",
    "engage", "engine", "enough", "ensure", "entire", "entity", "errand", "escape", "estate", "except",
    "excess", "excuse", "exempt", "expect", "export", "extend", "extent", "extern", "factor", "family",
    "famous", "faulty", "feeder", "fellow", "figure", "filter", "finish", "fisher", "flower", "folder",
    "follow", "forest", "forget", "formal", "former", "fossil", "fourth", "fusion", "future", "galaxy",
    "garden", "garlic", "gender", "genius", "gentle", "german", "global", "golden", "govern", "ground",
    "guilty", "gunner", "hangar", "happen", "harbor", "hardly", "health", "heaven", "height", "helium",
    "hidden", "highly", "honest", "horror", "hostel", "hourly", "hunter", "ignite", "immune", "impact",
    "import", "income", "indeed", "indigo", "indoor", "infant", "inform", "insect", "inside", "insist",
    "intend", "intent", "invite", "island", "itself", "jacket", "jungle", "kernel", "kidney", "kindly",
    "knight", "ladder", "launch", "lawyer", "leader", "league", "legacy", "legend", "length", "lesson",
    "letter", "liable", "likely", "listen", "little", "living", "loosen", "lounge", "lovely", "lumber",
    "luxury", "magnet", "mainly", "manage", "manner", "manual", "marble", "margin", "market", "marvel",
    "master", "matrix", "matter", "mature", "meadow", "medium", "member", "memory", "mental", "merely",
    "merger", "meteor", "middle", "mighty", "miller", "minute", "mirror", "modern", "modest", "module",
    "moment", "mostly", "mother", "motion", "museum", "myself", "narrow", "nation", "native", "nature",
    "nearby", "nearly", "nebula", "normal", "notice", "notify", "number", "object", "obtain", "occupy",
    "office", "offset", "online", "openly", "option", "orange", "origin", "output", "oxygen", "parent",
    "parish", "patent", "people", "period", "permit", "person", "photon", "pirate", "pixels", "planet",
    "plasma", "player", "please", "plenty", "pocket", "police", "policy", "polite", "poorly", "portal",
    "postal", "praise", "prefer", "pretty", "prison", "profit", "proper", "proton", "public", "pulsar",
    "punish", "pursue", "quasar", "random", "ranger", "rather", "rating", "reader", "really", "reason",
    "recent", "record", "reduce", "regard", "region", "relate", "relief", "remain", "remark", "remove",
    "render", "rental", "repair", "repeat", "report", "rescue", "resent", "resign", "resist", "result",
    "retail", "return", "review", "reward", "rhythm", "riding", "rocket", "rotate", "salary", "sample",
    "saturn", "saving", "school", "screen", "script", "season", "second", "secret", "sector", "secure",
    "select", "senior", "sensor", "series", "server", "shader", "shadow", "shaped", "shared", "shield",
    "should", "shower", "signal", "silent", "silver", "simple", "simply", "singer", "single", "sister",
    "slight", "smooth", "sniper", "source", "speech", "spirit", "spoken", "spread", "spring", "sprite",
    "static", "status", "steady", "stream", "strike", "string", "strong", "submit", "subtle", "sudden",
    "suffer", "sunset", "supply", "symbol", "system", "target", "techno", "temple", "tender", "thrust",
    "ticket", "travel", "treaty", "tribal", "twelve", "twenty", "typing", "unable", "unique", "unless",
    "update", "upload", "urgent", "useful", "valley", "vanish", "vector", "velvet", "vendor", "verbal",
    "verify", "victim", "violet", "visual", "volume", "vortex", "voyage", "walker", "wander", "wealth",
    "weapon", "weekly", "weight", "window", "winner", "winter", "wisdom", "wizard", "worker", "writer",
    "yellow", "zenith", "zephyr", "zombie",
};

// Tier 3: Level 8-9 (7-8 letters) - 160 unique words
static const char* const W_HARD[] = {
    "admiral", "airlock", "ancient", "battery", "browser", "capsule", "captain", "circuit", "cluster", "cockpit",
    "compass", "compile", "console", "courage", "crimson", "cruiser", "crystal", "current", "cyclone", "destiny",
    "diamond", "eclipse", "element", "emerald", "equally", "eternal", "evening", "extract", "fortune", "fractal",
    "freedom", "friends", "glacier", "granite", "gravity", "griffin", "harpoon", "horizon", "iceberg", "invader",
    "javelin", "journey", "jupiter", "kinetic", "lantern", "machine", "mercury", "message", "mineral", "mission",
    "monarch", "monitor", "monsoon", "mystery", "nervous", "network", "neutron", "nuclear", "orbital", "outpost",
    "partner", "phantom", "phoenix", "present", "program", "pyramid", "quantum", "quarter", "radiant", "rainbow",
    "reactor", "reentry", "scanner", "scarlet", "shelter", "shuttle", "silicon", "situate", "soldier", "station",
    "stealth", "stellar", "suggest", "sunrise", "thunder", "tornado", "triumph", "turbine", "uranium", "venture",
    "victory", "volcano", "voltage", "voyager", "warrior", "warship", "asteroid", "blizzard", "catalyst", "catapult",
    "compiler", "crescent", "defender", "detonate", "electric", "electron", "eruption", "fortress", "fragment", "gigabyte",
    "guardian", "hardware", "harmonic", "hyperion", "ignition", "illusion", "infinite", "keyboard", "keyframe", "keystone",
    "lifetime", "molecule", "momentum", "mountain", "nebulous", "nitrogen", "northern", "notebook", "obsidian", "orbiting",
    "overlock", "paradigm", "parallax", "photonic", "platinum", "polarity", "protocol", "sapphire", "sentinel", "software",
    "spectrum", "stardust", "starship", "sunshine", "terminal", "thruster", "titanium", "treasure", "twilight", "undersea",
    "universe", "vanguard", "variable", "velocity", "volcanic", "wildfire", "wireless", "wormhole", "yearning", "zeppelin",
};

// Tier 4: Level 10+ (9-12 letters) - 117 unique words
static const char* const W_EXPERT[] = {
    "adventure", "afterburn", "algorithm", "astronaut", "backspace", "bandwidth", "barricade", "blackhole", "brilliant", "capacitor",
    "challenge", "chronicle", "commander", "cosmonaut", "crossfire", "developer", "dimension", "discovery", "evolution", "firestorm",
    "fireworks", "framework", "frequency", "generator", "gladiator", "gunpowder", "hailstorm", "hurricane", "interface", "invisible",
    "jellyfish", "kilometer", "knowledge", "labyrinth", "landslide", "lightning", "lightyear", "magnetism", "magnitude", "mainframe",
    "meteorite", "microchip", "moonlight", "moonstone", "navigator", "nightfall", "operation", "optimizer", "overdrive", "planetary",
    "processor", "quicksand", "radiation", "raincloud", "recursion", "resonance", "satellite", "shockwave", "spaceship", "spacewalk",
    "starburst", "stargazer", "starlight", "supernova", "telemetry", "telescope", "terraform", "userspace", "waterfall", "whirlwind",
    "yesterday", "accelerate", "antimatter", "atmosphere", "battleship", "calculator", "cybernetic", "earthquake", "encryption", "expedition",
    "hemisphere", "hyperdrive", "hyperspace", "javascript", "juggernaut", "laboratory", "lightspeed", "microscope", "mothership", "navigation",
    "pathfinder", "propulsion", "quickstart", "rendezvous", "spacecraft", "technology", "teleporter", "trajectory", "typewriter", "wavelength",
    "constellate", "dreadnought", "exploration", "gravitation", "observatory", "overclocked", "quicksilver", "singularity", "starcruiser", "starfighter",
    "thunderbolt", "ultraviolet", "unbreakable", "windbreaker", "interstellar", "kaleidoscope", "stratosphere",
};

struct TierSlice { const char* const* ptr; int count; };
static const TierSlice TIERS[TIER_COUNT] = {
    {W_STARTER, static_cast<int>(sizeof(W_STARTER) / sizeof(W_STARTER[0]))},
    {W_EASY, static_cast<int>(sizeof(W_EASY) / sizeof(W_EASY[0]))},
    {W_MEDIUM, static_cast<int>(sizeof(W_MEDIUM) / sizeof(W_MEDIUM[0]))},
    {W_HARD, static_cast<int>(sizeof(W_HARD) / sizeof(W_HARD[0]))},
    {W_EXPERT, static_cast<int>(sizeof(W_EXPERT) / sizeof(W_EXPERT[0]))},
};

static const char* pickFromSlice(int tierIdx, int minLen, int maxLen) {
    tierIdx = std::max(0, std::min(static_cast<int>(TIER_COUNT) - 1, tierIdx));
    const auto& s = TIERS[tierIdx];
    std::uniform_int_distribution<int> d(0, s.count - 1);
    for (int tries = 0; tries < 48; ++tries) {
        const char* w = s.ptr[d(rng())];
        int len = static_cast<int>(std::strlen(w));
        if (len >= minLen && len <= maxLen) return w;
    }
    // Exact deterministic fallback scan across all tiers matching [minLen, maxLen]
    for (int pass = 0; pass < TIER_COUNT; ++pass) {
        const auto& t = TIERS[(tierIdx + pass) % TIER_COUNT];
        int start = std::uniform_int_distribution<int>(0, t.count - 1)(rng());
        for (int i = 0; i < t.count; ++i) {
            const char* w = t.ptr[(start + i) % t.count];
            int len = static_cast<int>(std::strlen(w));
            if (len >= minLen && len <= maxLen) return w;
        }
    }
    return s.ptr[d(rng())];
}

const char* pickWord(int tier, int minLen, int maxLen) {
    if (minLen > maxLen) std::swap(minLen, maxLen);
    // Map 3-tier game difficulty (0=easy, 1=medium, 2=hard) onto the 5-tier database
    if (tier <= 0) return pickFromSlice(minLen >= 5 ? TIER_EASY : TIER_STARTER, minLen, maxLen);
    if (tier == 1) return pickFromSlice(minLen >= 6 ? TIER_MEDIUM : TIER_EASY, minLen, maxLen);
    return pickFromSlice(maxLen >= 9 ? TIER_EXPERT : TIER_HARD, minLen, maxLen);
}

const char* pickWordForLevel(int level) {
    if (level <= 2) return pickFromSlice(TIER_STARTER, 3, 4);
    if (level <= 4) return pickFromSlice(TIER_EASY, 5, 5);
    if (level <= 7) return pickFromSlice(TIER_MEDIUM, 6, 6);
    if (level <= 9) return pickFromSlice(TIER_HARD, 7, 8);
    // Level 10+: mix challenging 7-12 letter words
    int t = (std::uniform_int_distribution<int>(0, 2)(rng()) == 0) ? TIER_EXPERT : TIER_HARD;
    return pickFromSlice(t, 7, 12);
}

int totalCount() {
    int sum = 0;
    for (const auto& t : TIERS) sum += t.count;
    return sum;
}

}  // namespace WordDB
