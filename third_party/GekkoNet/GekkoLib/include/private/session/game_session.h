#pragma once

#include <memory>

#include "gekkonet.h"
#include "gekko_types.h"
#include "session.h"
#include "backend.h"
#include "event.h"
#include "replay.h"
#include "sync.h"
#include "storage.h"

namespace Gekko {

	class GameSession : public GekkoSession {
    public:
        GameSession();

        void Init(GekkoConfig* config) override;

        void SetLocalDelay(i32 player, u8 delay) override;

        void SetRunahead(u8 runahead) override;

        void SetInputPredictionWindow(u8 window) override;

        void SetNetAdapter(GekkoNetAdapter* adapter) override;

        i32 AddActor(GekkoPlayerType type, GekkoNetAddress* addr) override;

        bool DisconnectActor(i32 actor) override;

        void SetDisconnectTimeout(u32 timeout) override;

        void AddLocalInput(i32 player, void* input) override;

        GekkoGameEvent** UpdateSession(i32* count) override;
        GekkoGameEvent** UpdateSessionHeld(i32* count) override;
        GekkoGameEvent** UpdateSessionReady(i32* count, bool allow_runahead) override;

        GekkoSessionEvent** Events(i32* count) override;

        void SetTimeSync(u32 max_us) override;
        f32 FramesAhead() override;
        i32 ConfirmedFrame() override;
        bool CommitHistoryBoundary(i32 frame) override;
        bool CopyState(i32 frame, void* dst, u32 capacity, u32* length) override;

        void NetworkStats(i32 player, GekkoNetworkStats* stats) override;
        u32 PeerReceiveIdleMs(i32 player) override;
        bool PeerInputStats(i32 player, GekkoPeerInputStats& stats) override;

        void RollbackStats(GekkoRollbackStats* stats) override;

        void NetworkPoll() override;

        bool StartRecording(bool save_initial_state, bool disable_compression) override;

        const u8* StopRecording(u32& length) override;

        const u8* PeekRecording(u32& length) override;

        bool RecordChecksums(u32 interval) override;

        bool SetReplayUserData(const u8* data, u32 length) override;

	private:
		GekkoGameEvent** UpdateSessionInternal(i32* count, bool held, bool poll = true, bool allow_runahead = true);
		void Poll();

        void UpdateRecording();

        void FlushRecording();

        void RecordInitialState();

        void RecordConfirmedChecksums();

        void CaptureChecksumState(Frame frame);

		bool AllActorsValid();

		void HandleReceivedInputs();

		void SendLocalInputs();

		u8 GetMinLocalDelay();

		bool IsPlayingLocally();

        bool IsLockstepActive() const;

		void AddDisconnectedPlayerInputs();

		void SendSpectatorInputs();

        void PrepareSpectatorStates();

        void CaptureSpectatorState();

		void HandleRollback();

		void HandleSavingConfirmedFrame();

		void HandleRunahead();

		void RewindRunahead();

		bool RollbackPending();

		bool ConfirmedSaveDue();

		Frame GetConfirmedFrame();

		bool ShouldStallAdvance();

        void SendSessionHealthCheck();

        void CaptureHealthState(Frame frame);

        void SkipUnreachableHealthFrame();

        void SendNetworkHealthCheck();

        void SessionIntegrityCheck();

	private:
        struct RollbackCounters {
            u32 count = 0;
            u32 last_frames = 0;
            u32 max_frames = 0;
            u32 stalls = 0;
            u64 total_frames = 0;
        };

		bool _started;

		Frame _last_saved_frame;
        Frame _history_floor = -1;

        Frame _last_sent_healthcheck;

		Frame _runahead_start_frame;

		u8 _runahead_frames;

		u8 _input_prediction_window;

		Frame _health_frame;

		bool _health_captured;

		std::unique_ptr<u8[]> _disconnected_input;

		GekkoConfig _config;

		SyncSystem _sync;

        GekkoNetAdapter* _host;

		MessageSystem _msg;

		StateStorage _storage;

        GameEventSystem _game_events;

        ReplaySystem _replay;

        StateEntry _spectator_state;

        StateEntry _health_state;

        static const Frame HEALTH_CHECK_INTERVAL = 16;

        // with limited saving, the confirmed frames a recording wants the checksum of.
        std::vector<std::unique_ptr<StateEntry>> _checksum_states;

        u32 _checksum_captures;

        Frame _last_checksum_capture;

        u32 _time_sync_max_us = 0;
        RollbackCounters _rollback_stats;
	};
}
