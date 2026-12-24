#pragma once

// The numbers of the packets of each phase, 26.4.1 (protocol 779), by the names in the reports of the game's data generator (packets.json):
// `...in` what the server sends, `...out` what is sent to it. test_net_protocol checks them against that file when it is there.
namespace falcon::net {

inline constexpr int kProtocolVersion = 779;

namespace login_in {
enum Id : int {
    LoginDisconnect, Key, LoginFinished, SetupCompression, CustomQuery, CookieRequest, ApplyOptions,
};
}

namespace login_out {
enum Id : int {
    Hello, Key, CustomQueryAnswer, LoginAcknowledged, CookieResponse, OptionsApplied,
};
}

namespace config_in {
enum Id : int {
    CookieRequest, CustomPayload, Disconnect, FinishConfiguration, KeepAlive, Ping, ResetChat, RegistryData, ResourcePackPop, ResourcePackPush,
    PostEffects, StoreCookie, Transfer, UpdateEnabledFeatures, UpdateTags, SelectKnownPacks, CustomReportDetails, ServerLinks, ClearDialog, ShowDialog,
    CodeOfConduct, Commands,
};
}

namespace config_out {
enum Id : int {
    ClientInformation, CookieResponse, CustomPayload, FinishConfiguration, KeepAlive, Pong, ResourcePack, SelectKnownPacks, CustomClickAction,
    AcceptCodeOfConduct,
};
}

namespace play_in {
enum Id : int {
    BundleDelimiter, AddEntity, AddEntityMotion, Animate, AwardStats, BlockChangedAck, BlockDestruction, BlockEntityData, BlockEvent, BlockUpdate,
    BossEvent, ChangeDifficulty, ChunkBatchFinished, ChunkBatchStart, ChunksBiomes, ClearTitles, CommandSuggestions, Commands, ContainerClose,
    ContainerSetContent, ContainerSetData, ContainerSetSlot, CookieRequest, Cooldown, CustomChatCompletions, CustomPayload, DamageEvent,
    DebugBlockValue, DebugChunkValue, DebugEntityValue, DebugEvent, DebugSample, DeleteChat, Disconnect, DisguisedChat, EntityEvent,
    EntityPositionSync, Explode, AddTransientBlock, ForgetLevelChunk, GameEvent, GameRuleValues, GameTestHighlightPos, MountScreenOpen, HurtAnimation,
    InitializeBorder, KeepAlive, LevelChunkWithLight, LevelEvent, LevelParticles, LightUpdate, Login, LowDiskSpaceWarning, MapItemData, MerchantOffers,
    MoveEntityPos, MoveEntityPosRot, MoveMinecartAlongTrack, MoveEntityRot, MoveVehicle, OpenBook, OpenScreen, OpenSignEditor, Ping, PongResponse,
    PlaceGhostRecipe, PlayerAbilities, PlayerChat, PlayerCombatEnd, PlayerCombatEnter, PlayerCombatKill, PlayerInfoRemove, PlayerInfoUpdate,
    PlayerLookAt, PlayerPosition, PlayerRotation, RecipeBookAdd, RecipeBookRemove, RecipeBookSettings, RemoveEntities, RemoveMobEffect, ResetScore,
    ResourcePackPop, ResourcePackPush, PostEffects, Respawn, RotateHead, SectionBlocksUpdate, SelectAdvancementsTab, ServerData, SetActionBarText,
    SetBorderCenter, SetBorderLerpSize, SetBorderSize, SetBorderWarningDelay, SetBorderWarningDistance, SetCamera, SetChunkCacheCenter,
    SetChunkCacheRadius, SetCursorItem, SetDefaultSpawnPosition, SetDisplayObjective, SetEntityData, SetEntityLink, SetEntityMotion, SetEquipment,
    SetExperience, SetHealth, SetHeldSlot, SetObjective, SetPassengers, SetPlayerInventory, SetPlayerTeam, SetScore, SetSimulationDistance,
    SetSubtitleText, SetTime, SetTitleText, SetTitlesAnimation, SoundEntity, Sound, StartConfiguration, StopSound, StoreCookie, SwingAnimation,
    SystemChat, TabList, TagQuery, TakeItemEntity, TeleportEntity, TestInstanceBlockStatus, TickingState, TickingStep, Transfer, UpdateAdvancements,
    UpdateAttributes, UpdateMobEffect, UpdateRecipes, UpdateTags, ProjectilePower, CustomReportDetails, ServerLinks, Waypoint, ClearDialog, ShowDialog,
};
}

namespace play_out {
enum Id : int {
    AcceptTeleportation, Attack, BlockEntityTagQuery, BundleItemSelected, ChangeDifficulty, ChangeGameMode, ChatAck, ChatCommand, ChatCommandSigned,
    Chat, ChatSessionUpdate, ChunkBatchReceived, ClientCommand, ClientTickEnd, ClientInformation, CommandSuggestion, ConfigurationAcknowledged,
    ContainerButtonClick, ContainerClick, ContainerClose, ContainerSlotStateChanged, CookieResponse, CustomPayload, DebugSubscriptionRequest, EditBook,
    EntityTagQuery, Interact, JigsawGenerate, KeepAlive, LockDifficulty, MovePlayerPos, MovePlayerPosRot, MovePlayerRot, MovePlayerStatusOnly,
    MoveVehicle, PaddleBoat, PickItemFromBlock, PickItemFromEntity, PingRequest, PlaceRecipe, PlayerAbilities, PlayerAction, PlayerCommand,
    PlayerInput, PlayerLoaded, Pong, Punch, RecipeBookChangeSettings, RecipeBookSeenRecipe, RenameItem, ResourcePack, SeenAdvancements, SelectTrade,
    SetBeacon, SetCarriedItem, SetCommandBlock, SetCommandMinecart, SetCreativeModeSlot, SetGameRule, SetJigsawBlock, SetStructureBlock, SetTestBlock,
    SignUpdate, SpectatorAction, TeleportToEntity, TestInstanceBlockAction, UseItemOn, UseItem, CustomClickAction,
};
}

}  // namespace falcon::net
