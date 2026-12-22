#pragma once

#include "gekkonet.h"
#include "gekko_types.h"

// define GekkoSession internally
struct GekkoSession {
    virtual void Init(GekkoConfig* config) = 0;
    virtual void SetLocalDelay(i32 player, u8 delay) {}
    virtual void SetRunahead(u8 runahead) {}
    virtual void SetInputPredictionWindow(u8 window) {}
    virtual void SetNetAdapter(GekkoNetAdapter* adapter) {}
    virtual i32 AddActor(GekkoPlayerType type, GekkoNetAddress* addr) { return -1; }
    virtual bool DisconnectActor(i32 actor) { return false; }
    virtual void SetDisconnectTimeout(u32 timeout) {}
    virtual void AddLocalInput(i32 player, void* input) {}
    virtual GekkoGameEvent** UpdateSession(i32* count) = 0;
    // KOV3 extension: transport + correction of already simulated frames only.
    virtual GekkoGameEvent** UpdateSessionHeld(i32* count) { *count = -1; return nullptr; }
    virtual GekkoGameEvent** UpdateSessionReady(i32* count, bool allow_runahead) { *count = -1; return nullptr; }
    virtual GekkoSessionEvent** Events(i32* count) = 0;
    virtual void SetTimeSync(u32 max_us) {}
    virtual f32 FramesAhead() { return 0.f; }
    virtual i32 ConfirmedFrame() { return -1; }
    virtual bool CommitHistoryBoundary(i32 frame) { return false; }
    virtual bool CopyState(i32 frame, void* dst, u32 capacity, u32* length) { return false; }
    virtual i32 SpectatorBufferedFrames() { return 0; }
    virtual void NetworkStats(i32 player, GekkoNetworkStats* stats) {}
    virtual u32 PeerReceiveIdleMs(i32 player) { return 0; }
    virtual bool PeerInputStats(i32, GekkoPeerInputStats&) { return false; }
    virtual void RollbackStats(GekkoRollbackStats* stats) { *stats = GekkoRollbackStats(); }
    virtual void NetworkPoll() {}
    virtual bool StartRecording(bool save_initial_state, bool disable_compression) { return false; }
    virtual const u8* StopRecording(u32& length) { return nullptr; }
    virtual const u8* PeekRecording(u32& length) { return nullptr; }
    virtual bool RecordChecksums(u32 interval) { return false; }
    virtual bool SetReplayUserData(const u8* data, u32 length) { return false; }
    virtual bool LoadReplay(const u8* replay_data, u32 length) { return false; }
    virtual const u8* ReplayUserData(u32& length) { length = 0; return nullptr; }
    virtual ~GekkoSession() = default;
};
