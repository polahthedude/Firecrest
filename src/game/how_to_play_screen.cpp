#include "falcon/game/how_to_play_screen.hpp"

#include "falcon/game/title_screen.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/text/font.hpp"
#include "falcon/ui/console_layout.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>

namespace falcon {

namespace {

struct Topic {
    const char* name;
    const char* text;  // (%s, %u ... are the scheme's buttons: buttonWords. A blank line starts a paragraph)
};
constexpr Topic kTopics[] = {
    {"Basics",
     "Minecraft is about placing blocks and taking them away again. By day you gather and build; at night monsters come out, so have a shelter ready before the sun goes down.\n\n"
     "%j jumps, and pressed twice in Creative it flies. %s sneaks: you make no sound and do not fall off an edge. Push forward twice to sprint.\n\n"
     "Hold %a to mine a block or hit something. %u places the block in your hand, uses the item, or opens what you look at.\n\n"
     "%i opens your inventory, %c the crafting menu, and %d drops what you hold."},
    {"HUD",
     "At the foot of the screen are the nine items you can hold; the one in the frame is in your hand.\n\n"
     "Above them are your hearts and your food. Hearts come back while you are well fed; an empty stomach takes them away. You cannot sprint when you are very hungry.\n\n"
     "Armour is shown over the hearts, and air over the food while you are under water. The green bar is experience: it is spent on enchantments, and lost when you die."},
    {"Inventory",
     "%i opens it. The top row of slots is what you carry in your hands, the others are your backpack. Beside your figure are four slots for armour and one for the other hand.\n\n"
     "Take a stack with Select and put it down in another slot. The Take Half and Quick Move buttons at the foot of the screen split a stack, or send it to the other part of the window at once.\n\n"
     "Point at an item to read its name and what it can do."},
    {"Chest",
     "A chest keeps what you do not want to carry. Put one down and press %u on it to open it: its slots are above, yours below.\n\n"
     "Two chests side by side become one large chest. A cat sitting on it, or a solid block on top, keeps it shut.\n\n"
     "A barrel holds as much and opens anywhere. An ender chest shows the same items wherever you find one."},
    {"Crafting",
     "%c opens the crafting menu. Choose a kind of item at the top, then the item; the grid shows what it is made of. What you are missing is marked red.\n\n"
     "By hand you can make the small things, such as planks, sticks and torches. For the rest, make a crafting table and press %u on it.\n\n"
     "Start with a tree: logs make planks, planks make sticks, a table and your first pickaxe."},
    {"Furnace",
     "A furnace cooks food and smelts ore. Make it from eight cobblestone.\n\n"
     "Put what is to be changed in the upper slot and something that burns in the lower one: coal, charcoal or wood. The result comes out at the right, with some experience.\n\n"
     "A smoker cooks food twice as fast, and a blast furnace does the same for ore. A campfire cooks four pieces without any fuel."},
    {"Farming",
     "Break grass for seeds. Turn earth near water into farmland with a hoe and press %u to plant them. Crops need light and time; bone meal hurries them.\n\n"
     "Wheat is ripe when it is golden. Carrots, potatoes and beetroot grow the same way; melons and pumpkins want a free block beside them.\n\n"
     "Do not jump on farmland: it turns back to earth."},
    {"Breeding",
     "Animals follow you when you hold what they like. Feed two of a kind and they have a young one.\n\n"
     "Cows, sheep and goats take wheat, pigs carrots and potatoes, chickens seeds, rabbits dandelions and carrots. Wolves must be tamed with bones first and then take meat; cats take raw fish.\n\n"
     "The parents need five minutes before they can do it again. The young grow up in twenty, sooner if you feed them."},
    {"Brewing",
     "A brewing stand takes a blaze rod and three stones. Light it with blaze powder and set up to three bottles of water in it.\n\n"
     "Nether wart comes first, and makes an awkward potion. The next ingredient decides what it does: sugar for speed, a golden carrot for night vision, a glistering melon for healing.\n\n"
     "Redstone makes it last longer, glowstone makes it stronger, and gunpowder makes a bottle to throw."},
    {"Enchanting",
     "Put a tool, a weapon, armour or a book on an enchanting table, with one to three pieces of lapis lazuli. You choose one of three enchantments and pay in experience.\n\n"
     "Bookshelves around the table, with one block of air between, make better ones: fifteen are enough for the best.\n\n"
     "A grindstone takes enchantments off again and gives some of the experience back."},
    {"Anvil",
     "An anvil mends an item with the stuff it is made of, or with another of its kind; the enchantments of both come together.\n\n"
     "It also puts an enchanted book on an item, and gives things a name. All of this costs experience, and more each time the same item is worked on.\n\n"
     "The anvil wears out in time. Do not stand under one that falls."},
    {"Trading",
     "Villagers who have work trade with you for emeralds. The block they work at decides what they are: a lectern makes a librarian, a composter a farmer.\n\n"
     "Press %u on one to see the offers. Take the result after putting in what is asked. They learn better trades as you use them, and refill their stock at their work place.\n\n"
     "Hitting them makes prices go up; saving their village from a raid brings them down."},
    {"Nether Portal",
     "Build an upright frame of obsidian, four blocks wide and five high. The corners may be left out. Light the inside with flint and steel, and stand in it.\n\n"
     "The Nether is hot and dangerous: water dries up, and beds explode. Every block you walk there is eight at home, so two portals make a short way.\n\n"
     "Wear a piece of gold, or the piglins will attack you."},
    {"Multiplayer",
     "Play Game, Join lists the servers you have added. Add one by its address, or connect to one straight away.\n\n"
     "%p shows who is playing. In the pause menu you find the chat.\n\n"
     "Servers that ask for an account need yours to be signed in first; it is listed on the same page."},
    {"Creative",
     "In Creative you have every block, take no harm, and break things at once.\n\n"
     "%i opens all the items, sorted by tabs: choose one and place it as often as you like.\n\n"
     "Press %j twice to fly. Hold it to rise and hold %s to sink. Press it twice again to land."},
};

}  // namespace

// ---- GlyphText ----

GlyphText::GlyphText(const Font& font, std::string_view text, int width) {
    const bool classic = controlSettings.scheme == ControlScheme::Classic;
    const int space = font.width(" ");
    lines.emplace_back();
    for (std::size_t at = 0; at < text.size();) {
        if (text[at] == '\n') lines.emplace_back(), ++at;
        else if (text[at] == ' ') ++at;
        else {
            const std::size_t end = std::min(text.find_first_of(" \n", at), text.size());
            const std::string_view word = text.substr(at, end - at);
            // A button may have a comma or a full stop after it, which stays with it.
            const int w = word[0] == kTipGlyph ? padGlyphWidth(word.substr(1, word.find_last_not_of(".,:;")), classic) + font.width(word.substr(word.find_last_not_of(".,:;") + 1)) : font.width(word);
            if (!lines.back().words.empty() && lines.back().width + space + w > width) lines.emplace_back();
            lines.back().width += (lines.back().words.empty() ? 0 : space) + w;
            lines.back().words.emplace_back(word);
            at = end;
        }
    }
}

void GlyphText::draw(GuiGraphics& graphics, std::size_t line, int x, int y) const {
    const bool classic = controlSettings.scheme == ControlScheme::Classic;
    const int space = graphics.textWidth(" ");
    for (const std::string& word : lines[line].words) {
        if (word[0] == kTipGlyph) {
            const std::size_t end = word.find_last_not_of(".,:;") + 1;
            x += drawPadGlyph(graphics, std::string_view(word).substr(1, end - 1), x, y + 3, classic);
            if (end < word.size()) graphics.text(word.substr(end), static_cast<float>(x), static_cast<float>(y), 0xFFFFFFFFu), x += graphics.textWidth(word.substr(end));
        } else {
            graphics.text(word, static_cast<float>(x), static_cast<float>(y), 0xFFFFFFFFu);
            x += graphics.textWidth(word);
        }
        x += space;
    }
}

// ---- the topics ----

int HowToPlayPage::topicCount() { return static_cast<int>(std::size(kTopics)); }
const char* HowToPlayPage::topicName(int topic) { return kTopics[topic].name; }
const char* HowToPlayPage::topicText(int topic) { return kTopics[topic].text; }

void HowToPlayScreen::addOptions() {
    for (int i = 0; i < HowToPlayPage::topicCount(); ++i) {
        auto button = std::make_unique<Button>(HowToPlayPage::topicName(i), 0, 0, kBigWidth, 18);
        button->onPress = [this, i] { navigator_.push(std::make_unique<HowToPlayPage>(navigator_, services_, i)); };
        addBig(std::move(button));
    }
}

// ---- a page ----

Rect HowToPlayPage::box() const {
    if (secondScreen.holds(width_)) return {4, 4, width_ - 8, height_ - 8};
    const ConsoleLogo l = consoleLogo(width_, height_);
    const int w = std::min(340, width_ - 12), y = l.bottom + 4;
    return {(width_ - w) / 2, y, w, height_ - 2 - y};
}

void HowToPlayPage::init() {
    text_ = GlyphText(font(), buttonWords(controlSettings.scheme, topicText(topic_)), box().width - 20);
    page_ = std::clamp(page_, 0, pages() - 1);
}

void HowToPlayPage::turn(int by) {
    if (by > 0 && last()) return onClose();
    page_ += by;
    if (page_ < 0 && topic_ > 0) --topic_, page_ = 1000;
    else if (page_ >= pages()) ++topic_, page_ = 0;
    page_ = std::max(page_, 0);
    relayout();
}

bool HowToPlayPage::mouseClicked(double, double, int button) {
    if (button != 0) return false;
    navigator_.playButtonClick();
    turn(1);
    return true;
}

bool HowToPlayPage::keyPressed(int key, int mods) {
    if (key == 262 || key == 264) return turn(1), true;   // right, down
    if (key == 263 || key == 265) return turn(-1), true;  // left, up
    return Screen::keyPressed(key, mods);
}

void HowToPlayPage::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    drawConsoleLogo(graphics, width_, height_);
    const Rect r = box();
    consoleTip(graphics, r.x, r.y, r.width, r.height);
    std::string heading = std::string(handheld ? "Manual" : "How To Play") + " : " + topicName(topic_);
    for (char& c : heading) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    graphics.text(heading, static_cast<float>(r.x + 10), static_cast<float>(r.y + 9), 0xFF80FF20u);
    if (pages() > 1) {
        const std::string at = std::to_string(page_ + 1) + "/" + std::to_string(pages());
        graphics.text(at, static_cast<float>(r.x + r.width - 10 - graphics.textWidth(at)), static_cast<float>(r.y + 9), 0xFFFFFFFFu);
    }
    const int first = page_ * perPage(), n = perPage();
    for (int i = first; i < std::min(static_cast<int>(text_.lines.size()), first + n); ++i) text_.draw(graphics, static_cast<std::size_t>(i), r.x + 10, r.y + 25 + (i - first) * GlyphText::kLine);
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
