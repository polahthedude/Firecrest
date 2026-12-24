#pragma once

// Structure templates: placing them (StructureTemplate.placeInWorld with its processors) and the template pieces of the
// structures made of a few templates.

#include "structures_internal.hpp"

namespace falcon::sdetail {

// StructurePlaceSettings: mirror 0 none, 1 left-right, 2 front-back; rotation 0 none, 1 clockwise 90, 2 180, 3 counterclockwise 90.
struct TemplateSettings {
    int mirror = 0, rotation = 0;
    std::array<int, 3> pivot{};
    BoundingBox box;  // where blocks may go (the chunk being decorated)
    ProcessorList processors;
    bool waterlogging = true;
    bool knownShape = false;  // (StructurePlaceSettings.setKnownShape: the blocks stay as the template has them)
    WorldgenRandom* random = nullptr;  // the settings' own random (fossils); null: each block's position seeds one
};

[[nodiscard]] std::array<int, 3> transformPos(std::array<int, 3> p, int mirror, int rotation, const std::array<int, 3>& pivot);
[[nodiscard]] BoundingBox templateBox(const std::array<int, 3>& size, const std::array<int, 3>& position, int rotation, const std::array<int, 3>& pivot, int mirror);
[[nodiscard]] inline BoundingBox templateBox(const StructureTemplate& t, const std::array<int, 3>& position, int rotation, const std::array<int, 3>& pivot, int mirror) {
    return templateBox(t.size, position, rotation, pivot, mirror);
}
// The template's blocks into the world (within settings.box); its data markers (metadata, position) when `markers` is given. Loot
// containers draw their seed from the piece's random. False when the template places nothing.
bool placeTemplate(const PieceWorld& w, const StructureTemplate& t, const std::array<int, 3>& position, const TemplateSettings& settings,
                   std::vector<std::pair<std::string, std::array<int, 3>>>* markers);

// TemplateStructurePiece and the ways its subclasses place themselves.
class TemplatePiece : public LegacyPiece {
public:
    enum class Handler { Plain, Shipwreck, Igloo, OceanRuin, RuinedPortal, Mansion, NetherFossil, EndCity } handler = Handler::Plain;
    const char* type = "";
    std::string templateName;
    std::shared_ptr<const StructureTemplate> tmpl;
    std::array<int, 3> position{}, pivot{};
    int rotation = 0, mirror = 0;
    std::shared_ptr<const ProcessorList> processorList;
    ProcessorList extraProcessors;
    std::vector<std::string> ignore;  // blocks left out before the processors
    bool waterlogging = true;
    // shipwreck
    bool beached = false, tooBig = false;
    int settledY = 0;
    // igloo
    std::array<int, 3> iglooOffset{};
    bool iglooTop = false;
    // ocean ruin
    bool large = false;
    // ruined portal
    PortalSetup portal;
    bool airPocket = false, cold = false;

    [[nodiscard]] const char* id() const override { return type; }
    void postProcess(const PieceWorld& w) const override;

private:
    void oceanRuinPostProcess(const PieceWorld& w, const TemplateSettings& settings) const;
    void ruinedPortalPostProcess(const PieceWorld& w, const TemplateSettings& settings) const;
};

std::unique_ptr<TemplatePiece> makeTemplatePiece(const StructureSystem::Impl& s, const char* type, const std::string& name, const std::array<int, 3>& position, int rotation,
                                                 int mirror, const std::array<int, 3>& pivot);

// The starts of shipwrecks and igloos: false for a structure of another kind.
bool templateStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub);

}  // namespace falcon::sdetail
