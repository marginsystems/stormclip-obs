/*
StormClip for OBS Studio
Copyright (C) 2026 Mergestorm, Inc. <contact@mergestorm.ai>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

// The StormClip dock: stream preset card, StormClip account & Restream ingest controls,
// and instant live-clip trigger (also bound to an OBS hotkey).

#pragma once

#include "api-model.hpp"
#include "clean-video-track.hpp"
#include "scene-layout.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace stormclip {

class RevealBox;
class SignIn;
class SwapLabel;

/** True only when STORMCLIP_SELFTEST points to an existing folder opted in with a .stormclip-selftest sentinel. */
bool isSelfTestArmed();

class Dock : public QWidget {
	Q_OBJECT

public:
	explicit Dock(QWidget *parent = nullptr);
	~Dock() override;

	/** Stop timers, cancel async callbacks, and block further frontend calls when OBS begins exiting. */
	void prepareShutdown();
	/** Synchronously attach Track 1 clean facecam before OBS starts its streaming output. */
	void onStreamingStarting();
	/** Synchronously clear the startup guard once OBS's streaming output is active. */
	void onStreamingStarted();
	/** Synchronously detach Track 1 clean facecam once streaming stops or scene collection cleans up. */
	void detachCleanVideoTrack();
	/** Synchronously update Track 1 clean facecam source when the active scene changes. */
	void syncCleanVideoSource();

public slots:
	/** Read OBS again: the profile, encoder, streaming service, and busy state. */
	void refresh();
	/** Refresh only the Clean Clip Audio card and audio source exclusion list. */
	void refreshCleanAudio();
	/** Schedule a debounced refresh + live telemetry check for the active OBS Program scene layout. */
	void onSceneLayoutChanged();
	/** Immediately refresh the Clip Layout card and push telemetry if streaming. */
	void refreshSceneLayoutNow();
	/** Push immediate start/stop layout telemetry when OBS streaming starts or stops. */
	void onStreamingStateChanged(bool streaming);
	/** Load saved account credentials (skipped in offline self-test mode) and poll StormClip. */
	void loadAccount();
	/** Refresh StormClip Restream and live recording state from the API. */
	void syncCloud();
	/** Trigger a 1-minute live clip (bound to the "StormClip: Clip Last Minute" OBS hotkey). */
	void clipLastMinute();
	/**
	 * Press the preset button once and write what happened to OBS's log. Run with STORMCLIP_SELFTEST armed
	 * (scripts/selftest-macos.sh / Test-Windows.ps1), so the whole path is checked in a real OBS.
	 */
	void selfTest();

private slots:
	void apply();
	void toggleCleanAudio();
	void toggleCleanVideo();
	void signInWithBrowser();
	void openSignInPage();
	void cancelSignIn();
	void useApiKey();
	void useBrowser();
	void connectAccount();
	void logOut();
	void startSwitch();
	void cancelSwitch();
	void linkRestream();
	void saveStreamTitle();
	void onServerSelectionChanged();

private:
	void applyStyle();
	void updateHeaderBadge();
	void updateCleanAudioUi();
	void updateSceneLayoutUi();
	void updateSceneLayoutSyncNote();
	void updateCleanVideoUi();
	void clearPendingStop();
	void preservePendingStop();
	void pushSceneLayout(bool streaming, bool force = false);
	void updateAccountUi();
	void updateAccountName();
	void updateSwitchButtons();
	QString accountName() const;
	void takeView(RestreamView view);
	void connectFailed(const QString &message);
	void checkKey(const std::string &key);
	void revokeOwnKey(const std::string &key);
	std::string signInPage() const;
	void connectWithoutRestream(const std::string &key, uint64_t attempt);
	void finishConnect(const std::string &key, RestreamView view);
	void forgetSession();
	void updateRestreamUi();
	void updateClipUi();
	void updatePollInterval();
	void setClipMinutes(int minutes);
	void triggerClip(int minutes);
	void resetAccountSession(const QString &accountMessage);
	void handleAuthRejected();
	void fetchLiveRecordings();
	std::string apiBaseUrl() const;

	std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
	uint64_t generation_ = 0;
	uint64_t connectSeq_ = 0;
	uint64_t restreamSeq_ = 0;
	uint64_t liveSeq_ = 0;
	uint64_t layoutSeq_ = 0;

	// Header
	QLabel *headerBadge_ = nullptr;
	QPushButton *refreshBtn_ = nullptr;

	// Preset card
	QLabel *presetBadge_ = nullptr;
	SwapLabel *status_ = nullptr;
	SwapLabel *detail_ = nullptr;
	SwapLabel *note_ = nullptr;
	QPushButton *button_ = nullptr;

	// Account & Restream card
	RevealBox *accountBox_ = nullptr;
	SwapLabel *accountName_ = nullptr;
	QPushButton *switchBtn_ = nullptr;
	QPushButton *logOutBtn_ = nullptr;
	RevealBox *connectBox_ = nullptr;
	SwapLabel *connectHint_ = nullptr;
	QLineEdit *apiKeyInput_ = nullptr;
	QPushButton *connectBtn_ = nullptr;
	/** One of these three is open inside the connect box: the browser, the code it has to approve, or a pasted key. */
	RevealBox *browserBox_ = nullptr;
	RevealBox *codeBox_ = nullptr;
	RevealBox *keyBox_ = nullptr;
	QPushButton *signInBtn_ = nullptr;
	SwapLabel *codeLabel_ = nullptr;
	SwapLabel *elsewhereLabel_ = nullptr;
	QPushButton *openAgainBtn_ = nullptr;
	QPushButton *cancelSignInBtn_ = nullptr;
	/** Leave the switch, from the browser's box and from the key's. */
	QPushButton *cancelSwitchBtn_ = nullptr;
	QPushButton *cancelKeySwitchBtn_ = nullptr;
	SignIn *signIn_ = nullptr;
	RevealBox *connectedBox_ = nullptr;
	RevealBox *restreamBox_ = nullptr;
	SwapLabel *restreamStatus_ = nullptr;
	QWidget *targetsRow_ = nullptr;
	QHBoxLayout *targetsLayout_ = nullptr;
	QWidget *restreamControls_ = nullptr;
	QComboBox *serverCombo_ = nullptr;
	SwapLabel *routeNote_ = nullptr;
	RevealBox *linkedBox_ = nullptr;
	RevealBox *linkBox_ = nullptr;
	QPushButton *linkRestreamBtn_ = nullptr;
	QLabel *linkedLabel_ = nullptr;
	QLineEdit *titleInput_ = nullptr;
	QPushButton *setTitleBtn_ = nullptr;
	SwapLabel *accountNote_ = nullptr;

	// Live Clip card
	RevealBox *clipBox_ = nullptr;
	QPushButton *clipMin1Btn_ = nullptr;
	QPushButton *clipMin2Btn_ = nullptr;
	QPushButton *clipMin5Btn_ = nullptr;
	QPushButton *clipBtn_ = nullptr;
	SwapLabel *clipNote_ = nullptr;

	// Clean Clip Audio card
	QLabel *cleanBadge_ = nullptr;
	SwapLabel *cleanStatus_ = nullptr;
	QPushButton *cleanToggleBtn_ = nullptr;
	SwapLabel *cleanNote_ = nullptr;
	QWidget *cleanSourcesBox_ = nullptr;
	QVBoxLayout *cleanSourcesLayout_ = nullptr;
	int cleanStreamTrack_ = 1;
	int cleanAudioTrack_ = 2;
	bool cleanAudioEnabled_ = false;
	bool cleanPendingRestart_ = false;
	bool updatingCleanSources_ = false;

	// Clip Layout card (zero-KB OBS scene-graph telemetry)
	QLabel *layoutBadge_ = nullptr;
	SwapLabel *layoutStatus_ = nullptr;
	SwapLabel *layoutSyncNote_ = nullptr;
	SwapLabel *layoutNote_ = nullptr;
	QWidget *layoutSourcesBox_ = nullptr;
	QVBoxLayout *layoutSourcesLayout_ = nullptr;
	QPushButton *cleanVideoToggleBtn_ = nullptr;
	SwapLabel *cleanVideoStatus_ = nullptr;
	SwapLabel *cleanVideoNote_ = nullptr;
	CleanVideoTrackController cleanVideoTrack_;
	CleanVideoTrackController cleanScreenTrack_{CleanVideoTrackController::Layer::Screen};
	bool cleanVideoEnabled_ = false;
	bool cleanVideoPendingRestart_ = false;
	/** True between STREAMING_STARTING and STREAMING_STARTED/STOPPED so refresh() does not detach during RTMP connect. */
	bool streamingStarting_ = false;
	/** True after this plugin lowered Track 0 encoder bitrate to 4800 kbps for an active Track 1 stream. */
	bool mainBitrateAdjusted_ = false;
	bool roleOverridesLoaded_ = false;
	uint64_t streamStartSeq_ = 0;
	QPointer<QTimer> layoutDebounceTimer_;
	RoleOverrides roleOverrides_;
	ResolvedSceneLayout currentLayout_;
	std::string lastLayoutSignature_;
	std::string activeStreamRestreamKeyId_;
	std::string pendingStopRestreamKeyId_;
	std::string pendingStopKeyPrefix_;
	struct PendingLayoutPush {
		bool streaming = false;
		bool force = false;
	};
	std::optional<PendingLayoutPush> pendingLayoutPush_;
	int64_t lastLayoutSentMs_ = 0;
	bool sentLiveThisStream_ = false;
	bool layoutPushInFlight_ = false;
	bool layoutPushInFlightStreaming_ = false;
	uint64_t layoutPushInFlightGen_ = 0;
	bool layoutSyncedLive_ = false;
	bool lastLayoutPushFailed_ = false;
	bool stopPushPending_ = false;
	bool updatingLayoutSources_ = false;

	QPointer<QTimer> pollTimer_;
	QPointer<QTimer> selfTestTimer_;

	struct PendingRestreamLink {
		std::string serverUrl;
		std::string streamKey;
		QString serverName;
		bool persistedOnDisk = false;
	};

	std::string lastProfile_;
	std::string apiKey_;
	std::optional<RestreamView> restreamView_;
	std::optional<LiveRecording> activeRecording_;
	std::optional<PendingRestreamLink> pendingRestreamLink_;
	bool titleEdited_ = false;
	int clipMinutes_ = 1;

	bool applying_ = false;
	bool connecting_ = false;
	/** Another account is being signed in to; the account in use stays until that one is accepted. */
	bool switching_ = false;
	/** The person would rather paste an API key. */
	bool useKey_ = false;
	bool linkingRestream_ = false;
	bool savingTitle_ = false;
	bool clipping_ = false;
	bool authRejected_ = false;
	bool pendingRestart_ = false;
	bool shuttingDown_ = false;
};

} // namespace stormclip
