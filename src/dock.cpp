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

#include "dock.hpp"

#include "http.hpp"
#include "secrets.hpp"
#include "setup.hpp"
#include "swap-label.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/config-file.h>

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <utility>

namespace stormclip {

namespace {

const char *const kDefaultApiBase = "https://stormclip.live";
const char *const kDashboard = "https://stormclip.live/dashboard";
const char *const kSelfTestSentinel = ".stormclip-selftest";
constexpr int kPollLiveMs = 10000;
constexpr int kPollIdleMs = 45000;
constexpr int kLayoutDebounceMs = 400;
constexpr int64_t kLayoutRetryMs = 60000;
constexpr int64_t kLayoutHeartbeatMs = 3600000;

int64_t monotonicMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

QString tr_(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

bool matchesAccountIdentity(const std::string &targetRestreamKeyId, const std::string &targetKeyPrefix,
			    const std::string &apiKey, const std::optional<RestreamView> &view)
{
	if (!targetRestreamKeyId.empty())
		return view.has_value() && !view->locked && view->keyId == targetRestreamKeyId;
	const std::string prefix = extractApiKeyPrefix(apiKey);
	return !targetKeyPrefix.empty() && !prefix.empty() && prefix == targetKeyPrefix;
}

std::filesystem::path findStormClipProfileDir()
{
	char *curPathRaw = obs_frontend_get_current_profile_path();
	if (!curPathRaw || !*curPathRaw) {
		bfree(curPathRaw);
		return {};
	}
	const std::filesystem::path curDir = std::filesystem::u8path(curPathRaw);
	bfree(curPathRaw);

	char *curNameRaw = obs_frontend_get_current_profile();
	const std::string curName = curNameRaw ? curNameRaw : "";
	bfree(curNameRaw);

	if (curName == kProfileName)
		return curDir;

	const std::filesystem::path profilesRoot = curDir.parent_path();
	std::error_code ec;
	for (const auto &entry : std::filesystem::directory_iterator(profilesRoot, ec)) {
		if (ec || !entry.is_directory(ec))
			continue;
		const std::filesystem::path iniPath = entry.path() / "basic.ini";
		if (!std::filesystem::is_regular_file(iniPath, ec))
			continue;
		config_t *cfg = nullptr;
		if (config_open(&cfg, iniPath.u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS || !cfg)
			continue;
		const char *nameRaw = config_get_string(cfg, "General", "Name");
		const std::string name = (nameRaw && *nameRaw) ? nameRaw : entry.path().filename().u8string();
		config_close(cfg);
		if (name == kProfileName)
			return entry.path();
	}
	return {};
}

bool writeStormClipServiceFileAt(const std::filesystem::path &targetDir, const std::string &serverUrl,
				 const std::string &streamKey)
{
	if (targetDir.empty() || !isValidRtmpUrl(serverUrl) || extractRestreamKeyId(streamKey).empty())
		return false;

	OBSDataAutoRelease settings = obs_data_create();
	OBSDataAutoRelease data = obs_data_create();
	if (!settings || !data)
		return false;
	obs_data_set_string(settings, "server", serverUrl.c_str());
	obs_data_set_string(settings, "key", streamKey.c_str());
	obs_data_set_string(data, "type", "rtmp_custom");
	obs_data_set_obj(data, "settings", settings);

	const std::filesystem::path servicePath = targetDir / "service.json";
	return obs_data_save_json_safe(data, servicePath.u8string().c_str(), "tmp", "bak");
}

bool writePendingStormClipServiceFile(const std::string &serverUrl, const std::string &streamKey)
{
	return writeStormClipServiceFileAt(findStormClipProfileDir(), serverUrl, streamKey);
}

bool ensureStormClipProfileActive()
{
	char *curNameRaw = obs_frontend_get_current_profile();
	const std::string before = curNameRaw ? curNameRaw : "";
	bfree(curNameRaw);
	if (before == kProfileName)
		return true;

	bool exists = false;
	char **list = obs_frontend_get_profiles();
	for (char **name = list; name && *name; ++name) {
		if (std::string(*name) == kProfileName) {
			exists = true;
			break;
		}
	}
	bfree(list);

	if (exists)
		obs_frontend_set_current_profile(kProfileName);
	else
		obs_frontend_duplicate_profile(kProfileName);

	char *afterRaw = obs_frontend_get_current_profile();
	const std::string after = afterRaw ? afterRaw : "";
	bfree(afterRaw);
	if (after == kProfileName)
		return true;
	if (!before.empty() && after != before)
		obs_frontend_set_current_profile(before.c_str());
	return false;
}

struct ScopeReset {
	bool &flag;
	~ScopeReset() { flag = false; }
};

void setBadgeState(QLabel *badge, const QString &text, const char *state)
{
	if (!badge)
		return;
	badge->setText(text);
	badge->setProperty("state", QString::fromLatin1(state));
	badge->style()->unpolish(badge);
	badge->style()->polish(badge);
}

QFrame *makeCard(QWidget *parent, QVBoxLayout **outLayout)
{
	auto *card = new QFrame(parent);
	card->setObjectName(QStringLiteral("scCard"));
	card->setFrameShape(QFrame::NoFrame);
	auto *layout = new QVBoxLayout(card);
	layout->setContentsMargins(12, 10, 12, 10);
	layout->setSpacing(8);
	if (outLayout)
		*outLayout = layout;
	return card;
}

QLabel *makeSectionHeader(const QString &text, QWidget *parent)
{
	auto *label = new QLabel(text, parent);
	label->setObjectName(QStringLiteral("scSection"));
	return label;
}

} // namespace

bool isSelfTestArmed()
{
	const QString folder = qEnvironmentVariable("STORMCLIP_SELFTEST");
	if (folder.isEmpty() || !QFileInfo(folder).isDir())
		return false;
	return QFileInfo(QDir(folder).filePath(QString::fromUtf8(kSelfTestSentinel))).isFile();
}

Dock::Dock(QWidget *parent) : QWidget(parent)
{
	setObjectName(QStringLiteral("stormclipDock"));
	applyStyle();

	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->setSpacing(0);

	// Header bar
	auto *header = new QWidget(this);
	header->setObjectName(QStringLiteral("scHeader"));
	auto *headerLayout = new QHBoxLayout(header);
	headerLayout->setContentsMargins(12, 10, 12, 8);
	headerLayout->setSpacing(6);

	auto *brand = new QLabel(tr_("Dock.Title"), header);
	brand->setObjectName(QStringLiteral("scBrand"));
	auto *ver = new QLabel(QStringLiteral("v%1").arg(QString::fromUtf8(PLUGIN_VERSION)), header);
	ver->setObjectName(QStringLiteral("scVersion"));

	headerBadge_ = new QLabel(tr_("Dock.BadgeSetup"), header);
	headerBadge_->setObjectName(QStringLiteral("scBadge"));

	refreshBtn_ = new QPushButton(QStringLiteral("\u21BB"), header);
	refreshBtn_->setObjectName(QStringLiteral("scIconBtn"));
	refreshBtn_->setToolTip(tr_("Dock.RefreshTooltip"));
	refreshBtn_->setFixedSize(24, 24);
	refreshBtn_->setVisible(false);

	headerLayout->addWidget(brand);
	headerLayout->addWidget(ver);
	headerLayout->addStretch(1);
	headerLayout->addWidget(headerBadge_);
	headerLayout->addWidget(refreshBtn_);
	outer->addWidget(header);

	// Scrollable body
	auto *scroll = new QScrollArea(this);
	scroll->setObjectName(QStringLiteral("scScroll"));
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	auto *content = new QWidget(scroll);
	content->setObjectName(QStringLiteral("scContent"));
	auto *body = new QVBoxLayout(content);
	body->setContentsMargins(10, 4, 10, 8);
	body->setSpacing(10);

	// Card 1: Stream Preset
	QVBoxLayout *presetLayout = nullptr;
	auto *presetCard = makeCard(content, &presetLayout);

	auto *presetHeader = new QHBoxLayout();
	presetHeader->setSpacing(6);
	presetHeader->addWidget(makeSectionHeader(tr_("Dock.SectionPreset"), presetCard));
	presetHeader->addStretch(1);
	presetBadge_ = new QLabel(tr_("Dock.BadgeSetup"), presetCard);
	presetBadge_->setObjectName(QStringLiteral("scBadge"));
	presetHeader->addWidget(presetBadge_);
	presetLayout->addLayout(presetHeader);

	status_ = new SwapLabel(presetCard);
	detail_ = new SwapLabel(presetCard);
	detail_->setSecondary(true);
	button_ = new QPushButton(tr_("Dock.Apply"), presetCard);
	button_->setObjectName(QStringLiteral("scPrimaryBtn"));
	note_ = new SwapLabel(presetCard);
	note_->setSecondary(true);

	presetLayout->addWidget(status_);
	presetLayout->addWidget(detail_);
	presetLayout->addWidget(button_);
	presetLayout->addWidget(note_);
	body->addWidget(presetCard);

	// Card 2: StormClip Account & Restream
	QVBoxLayout *accountLayout = nullptr;
	auto *accountCard = makeCard(content, &accountLayout);

	auto *accountHeader = new QHBoxLayout();
	accountHeader->setSpacing(6);
	accountHeader->addWidget(makeSectionHeader(tr_("Dock.SectionAccount"), accountCard));
	accountHeader->addStretch(1);
	disconnectBtn_ = new QPushButton(tr_("Dock.Disconnect"), accountCard);
	disconnectBtn_->setObjectName(QStringLiteral("scLinkBtn"));
	disconnectBtn_->setVisible(false);
	accountHeader->addWidget(disconnectBtn_);
	accountLayout->addLayout(accountHeader);

	// Signed-out pane
	connectPane_ = new QWidget(accountCard);
	auto *connectLayout = new QVBoxLayout(connectPane_);
	connectLayout->setContentsMargins(0, 0, 0, 0);
	connectLayout->setSpacing(8);

	auto *connectHint = new QLabel(tr_("Dock.ConnectHint"), connectPane_);
	connectHint->setObjectName(QStringLiteral("scMuted"));
	connectHint->setWordWrap(true);

	apiKeyInput_ = new QLineEdit(connectPane_);
	apiKeyInput_->setObjectName(QStringLiteral("scInput"));
	apiKeyInput_->setEchoMode(QLineEdit::Password);
	apiKeyInput_->setPlaceholderText(tr_("Dock.ApiKeyPlaceholder"));

	auto *connectActions = new QHBoxLayout();
	connectActions->setSpacing(6);
	connectBtn_ = new QPushButton(tr_("Dock.Connect"), connectPane_);
	connectBtn_->setObjectName(QStringLiteral("scPrimaryBtn"));
	auto *getKeyBtn = new QPushButton(tr_("Dock.GetKey"), connectPane_);
	getKeyBtn->setObjectName(QStringLiteral("scSecondaryBtn"));
	connectActions->addWidget(connectBtn_, 1);
	connectActions->addWidget(getKeyBtn);

	connectLayout->addWidget(connectHint);
	connectLayout->addWidget(apiKeyInput_);
	connectLayout->addLayout(connectActions);
	accountLayout->addWidget(connectPane_);

	// Signed-in pane
	connectedPane_ = new QWidget(accountCard);
	connectedPane_->setVisible(false);
	auto *connectedLayout = new QVBoxLayout(connectedPane_);
	connectedLayout->setContentsMargins(0, 0, 0, 0);
	connectedLayout->setSpacing(8);

	restreamStatus_ = new SwapLabel(connectedPane_);
	connectedLayout->addWidget(restreamStatus_);

	targetsRow_ = new QWidget(connectedPane_);
	targetsLayout_ = new QHBoxLayout(targetsRow_);
	targetsLayout_->setContentsMargins(0, 0, 0, 0);
	targetsLayout_->setSpacing(6);
	targetsRow_->setVisible(false);
	connectedLayout->addWidget(targetsRow_);

	restreamControls_ = new QWidget(connectedPane_);
	auto *rcLayout = new QVBoxLayout(restreamControls_);
	rcLayout->setContentsMargins(0, 0, 0, 0);
	rcLayout->setSpacing(6);

	serverCombo_ = new QComboBox(restreamControls_);
	serverCombo_->setObjectName(QStringLiteral("scCombo"));
	linkedLabel_ = new QLabel(restreamControls_);
	linkedLabel_->setObjectName(QStringLiteral("scLinked"));
	linkedLabel_->setWordWrap(true);
	linkedLabel_->setVisible(false);
	linkRestreamBtn_ = new QPushButton(tr_("Dock.RestreamLink"), restreamControls_);
	linkRestreamBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));

	rcLayout->addWidget(serverCombo_);
	rcLayout->addWidget(linkedLabel_);
	rcLayout->addWidget(linkRestreamBtn_);
	connectedLayout->addWidget(restreamControls_);

	titleRow_ = new QWidget(connectedPane_);
	auto *titleLayout = new QHBoxLayout(titleRow_);
	titleLayout->setContentsMargins(0, 0, 0, 0);
	titleLayout->setSpacing(6);
	titleInput_ = new QLineEdit(titleRow_);
	titleInput_->setObjectName(QStringLiteral("scInput"));
	titleInput_->setPlaceholderText(tr_("Dock.TitlePlaceholder"));
	setTitleBtn_ = new QPushButton(tr_("Dock.SetTitle"), titleRow_);
	setTitleBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));
	titleLayout->addWidget(titleInput_, 1);
	titleLayout->addWidget(setTitleBtn_);
	connectedLayout->addWidget(titleRow_);

	accountLayout->addWidget(connectedPane_);

	accountNote_ = new SwapLabel(accountCard);
	accountNote_->setSecondary(true);
	accountLayout->addWidget(accountNote_);
	body->addWidget(accountCard);

	// Card 3: Live Clip (shown when connected)
	QVBoxLayout *clipLayout = nullptr;
	clipCard_ = makeCard(content, &clipLayout);
	clipCard_->setVisible(false);

	auto *clipHeader = new QHBoxLayout();
	clipHeader->setSpacing(4);
	clipHeader->addWidget(makeSectionHeader(tr_("Dock.SectionClip"), clipCard_));
	clipHeader->addStretch(1);

	auto makeDurBtn = [&](const QString &label, int minutes) {
		auto *b = new QPushButton(label, clipCard_);
		b->setObjectName(QStringLiteral("scPillBtn"));
		b->setCheckable(true);
		connect(b, &QPushButton::clicked, this, [this, minutes]() { setClipMinutes(minutes); });
		return b;
	};
	clipMin1Btn_ = makeDurBtn(QStringLiteral("1m"), 1);
	clipMin2Btn_ = makeDurBtn(QStringLiteral("2m"), 2);
	clipMin5Btn_ = makeDurBtn(QStringLiteral("5m"), 5);
	clipHeader->addWidget(clipMin1Btn_);
	clipHeader->addWidget(clipMin2Btn_);
	clipHeader->addWidget(clipMin5Btn_);
	clipLayout->addLayout(clipHeader);

	clipBtn_ = new QPushButton(tr_("Dock.ClipNow").arg(1), clipCard_);
	clipBtn_->setObjectName(QStringLiteral("scClipBtn"));
	clipNote_ = new SwapLabel(clipCard_);
	clipNote_->setSecondary(true);
	auto *hotkeyHint = new QLabel(tr_("Dock.HotkeyHint"), clipCard_);
	hotkeyHint->setObjectName(QStringLiteral("scHint"));
	hotkeyHint->setWordWrap(true);

	clipLayout->addWidget(clipBtn_);
	clipLayout->addWidget(clipNote_);
	clipLayout->addWidget(hotkeyHint);
	body->addWidget(clipCard_);

	// Card 4: Clean Clip Audio (Enhanced RTMP v2 multitrack via OBS Custom Server VOD Track)
	QVBoxLayout *cleanLayout = nullptr;
	auto *cleanCard = makeCard(content, &cleanLayout);

	auto *cleanHeader = new QHBoxLayout();
	cleanHeader->setSpacing(6);
	cleanHeader->addWidget(makeSectionHeader(tr_("Dock.SectionCleanAudio"), cleanCard));
	cleanHeader->addStretch(1);
	cleanBadge_ = new QLabel(tr_("Dock.BadgeOff"), cleanCard);
	cleanBadge_->setObjectName(QStringLiteral("scBadge"));
	cleanHeader->addWidget(cleanBadge_);
	cleanLayout->addLayout(cleanHeader);

	cleanStatus_ = new SwapLabel(cleanCard);
	cleanStatus_->setSecondary(true);
	cleanToggleBtn_ = new QPushButton(tr_("Dock.CleanAudioEnable"), cleanCard);
	cleanToggleBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));
	cleanNote_ = new SwapLabel(cleanCard);
	cleanNote_->setSecondary(true);

	cleanSourcesBox_ = new QWidget(cleanCard);
	cleanSourcesLayout_ = new QVBoxLayout(cleanSourcesBox_);
	cleanSourcesLayout_->setContentsMargins(0, 2, 0, 0);
	cleanSourcesLayout_->setSpacing(4);
	cleanSourcesBox_->setVisible(false);

	cleanLayout->addWidget(cleanStatus_);
	cleanLayout->addWidget(cleanToggleBtn_);
	cleanLayout->addWidget(cleanSourcesBox_);
	cleanLayout->addWidget(cleanNote_);
	body->addWidget(cleanCard);

	// Card 5: Clip Layout (zero-KB OBS scene-graph layout telemetry)
	QVBoxLayout *layoutCardBox = nullptr;
	auto *layoutCard = makeCard(content, &layoutCardBox);

	auto *layoutHeader = new QHBoxLayout();
	layoutHeader->setSpacing(6);
	layoutHeader->addWidget(makeSectionHeader(tr_("Dock.SectionClipLayout"), layoutCard));
	layoutHeader->addStretch(1);
	layoutBadge_ = new QLabel(tr_("Dock.LayoutBadgeFit"), layoutCard);
	layoutBadge_->setObjectName(QStringLiteral("scBadge"));
	layoutHeader->addWidget(layoutBadge_);
	layoutCardBox->addLayout(layoutHeader);

	layoutStatus_ = new SwapLabel(layoutCard);
	layoutStatus_->setSecondary(true);
	layoutSyncNote_ = new SwapLabel(layoutCard);
	layoutSyncNote_->setSecondary(true);
	layoutNote_ = new SwapLabel(layoutCard);
	layoutNote_->setSecondary(true);

	layoutSourcesBox_ = new QWidget(layoutCard);
	layoutSourcesLayout_ = new QVBoxLayout(layoutSourcesBox_);
	layoutSourcesLayout_->setContentsMargins(0, 2, 0, 0);
	layoutSourcesLayout_->setSpacing(4);
	layoutSourcesBox_->setVisible(false);

	layoutCardBox->addWidget(layoutStatus_);
	layoutCardBox->addWidget(layoutSyncNote_);
	layoutCardBox->addWidget(layoutSourcesBox_);
	layoutCardBox->addWidget(layoutNote_);

	auto *cleanVideoDivider = new QFrame(layoutCard);
	cleanVideoDivider->setFrameShape(QFrame::HLine);
	cleanVideoDivider->setObjectName(QStringLiteral("scDivider"));
	cleanVideoStatus_ = new SwapLabel(layoutCard);
	cleanVideoStatus_->setSecondary(true);
	cleanVideoToggleBtn_ = new QPushButton(tr_("Dock.CleanVideoEnable"), layoutCard);
	cleanVideoToggleBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));
	cleanVideoNote_ = new SwapLabel(layoutCard);
	cleanVideoNote_->setSecondary(true);
	layoutCardBox->addWidget(cleanVideoDivider);
	layoutCardBox->addWidget(cleanVideoStatus_);
	layoutCardBox->addWidget(cleanVideoToggleBtn_);
	layoutCardBox->addWidget(cleanVideoNote_);
	body->addWidget(layoutCard);

	body->addStretch(1);
	scroll->setWidget(content);
	outer->addWidget(scroll, 1);

	// Footer
	auto *footer = new QWidget(this);
	auto *footerLayout = new QHBoxLayout(footer);
	footerLayout->setContentsMargins(10, 6, 10, 10);
	footerLayout->setSpacing(6);
	auto *open = new QPushButton(tr_("Dock.Open"), footer);
	open->setObjectName(QStringLiteral("scFooterBtn"));
	footerLayout->addWidget(open);
	outer->addWidget(footer);

	pollTimer_ = new QTimer(this);
	connect(pollTimer_, &QTimer::timeout, this, &Dock::syncCloud);

	layoutDebounceTimer_ = new QTimer(this);
	layoutDebounceTimer_->setSingleShot(true);
	layoutDebounceTimer_->setInterval(kLayoutDebounceMs);
	connect(layoutDebounceTimer_, &QTimer::timeout, this, &Dock::refreshSceneLayoutNow);

	connect(button_, &QPushButton::clicked, this, &Dock::apply);
	connect(cleanToggleBtn_, &QPushButton::clicked, this, &Dock::toggleCleanAudio);
	connect(cleanVideoToggleBtn_, &QPushButton::clicked, this, &Dock::toggleCleanVideo);
	connect(refreshBtn_, &QPushButton::clicked, this, &Dock::syncCloud);
	connect(connectBtn_, &QPushButton::clicked, this, &Dock::connectAccount);
	connect(apiKeyInput_, &QLineEdit::returnPressed, this, &Dock::connectAccount);
	connect(disconnectBtn_, &QPushButton::clicked, this, &Dock::disconnectAccount);
	connect(linkRestreamBtn_, &QPushButton::clicked, this, &Dock::linkRestream);
	connect(serverCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
		&Dock::onServerSelectionChanged);
	connect(setTitleBtn_, &QPushButton::clicked, this, &Dock::saveStreamTitle);
	connect(titleInput_, &QLineEdit::returnPressed, this, &Dock::saveStreamTitle);
	connect(titleInput_, &QLineEdit::textEdited, this, [this]() { titleEdited_ = true; });
	connect(clipBtn_, &QPushButton::clicked, this, [this]() { triggerClip(clipMinutes_); });
	connect(getKeyBtn, &QPushButton::clicked, this,
		[]() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kDashboard))); });
	connect(open, &QPushButton::clicked, this,
		[]() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kDashboard))); });

	setClipMinutes(1);
}

Dock::~Dock()
{
	alive_->store(false);
	std::fill(apiKey_.begin(), apiKey_.end(), '\0');
	apiKey_.clear();
	if (pendingRestreamLink_.has_value()) {
		std::fill(pendingRestreamLink_->streamKey.begin(), pendingRestreamLink_->streamKey.end(), '\0');
		pendingRestreamLink_.reset();
	}
}

void Dock::applyStyle()
{
	setStyleSheet(QStringLiteral(R"(
#stormclipDock #scScroll, #stormclipDock #scContent {
	background: transparent;
}
#stormclipDock #scBrand {
	font-size: 14px;
	font-weight: 700;
	letter-spacing: 0.2px;
}
#stormclipDock #scVersion {
	font-size: 11px;
	opacity: 0.55;
}
#stormclipDock #scCard {
	background-color: rgba(128, 128, 128, 0.08);
	border: 1px solid rgba(128, 128, 128, 0.18);
	border-radius: 8px;
}
#stormclipDock #scSection {
	font-size: 10px;
	font-weight: 700;
	letter-spacing: 0.8px;
	color: rgba(180, 188, 200, 0.85);
}
#stormclipDock #scMuted {
	font-size: 12px;
	color: rgba(180, 188, 200, 0.85);
}
#stormclipDock #scHint {
	font-size: 11px;
	color: rgba(160, 168, 180, 0.72);
}
#stormclipDock #scLinked {
	font-size: 12px;
	font-weight: 600;
	color: #34d399;
}
#stormclipDock #scBadge {
	font-size: 10px;
	font-weight: 700;
	letter-spacing: 0.5px;
	padding: 2px 7px;
	border-radius: 9px;
	background-color: rgba(128, 128, 128, 0.2);
	color: #cbd5e1;
}
#stormclipDock #scBadge[state="ready"] {
	background-color: rgba(34, 197, 94, 0.18);
	color: #4ade80;
	border: 1px solid rgba(34, 197, 94, 0.35);
}
#stormclipDock #scBadge[state="live"] {
	background-color: rgba(239, 68, 68, 0.22);
	color: #f87171;
	border: 1px solid rgba(239, 68, 68, 0.45);
}
#stormclipDock #scBadge[state="setup"] {
	background-color: rgba(245, 158, 11, 0.18);
	color: #fbbf24;
	border: 1px solid rgba(245, 158, 11, 0.35);
}
#stormclipDock #scBadge[state="error"] {
	background-color: rgba(239, 68, 68, 0.18);
	color: #f87171;
	border: 1px solid rgba(239, 68, 68, 0.35);
}
#stormclipDock #scPrimaryBtn {
	background-color: #2563eb;
	color: #ffffff;
	border: none;
	border-radius: 6px;
	padding: 7px 12px;
	font-weight: 600;
}
#stormclipDock #scPrimaryBtn:hover {
	background-color: #3b82f6;
}
#stormclipDock #scPrimaryBtn:pressed {
	background-color: #1d4ed8;
}
#stormclipDock #scPrimaryBtn:disabled {
	background-color: rgba(128, 128, 128, 0.22);
	color: rgba(200, 205, 215, 0.5);
}
#stormclipDock #scClipBtn {
	background-color: #e11d48;
	color: #ffffff;
	border: none;
	border-radius: 6px;
	padding: 9px 12px;
	font-weight: 700;
}
#stormclipDock #scClipBtn:hover {
	background-color: #f43f5e;
}
#stormclipDock #scClipBtn:pressed {
	background-color: #be123c;
}
#stormclipDock #scClipBtn:disabled {
	background-color: rgba(128, 128, 128, 0.2);
	color: rgba(200, 205, 215, 0.48);
}
#stormclipDock #scSecondaryBtn, #stormclipDock #scFooterBtn {
	background-color: rgba(128, 128, 128, 0.16);
	border: 1px solid rgba(128, 128, 128, 0.24);
	border-radius: 6px;
	padding: 6px 10px;
	font-weight: 500;
}
#stormclipDock #scSecondaryBtn:hover, #stormclipDock #scFooterBtn:hover {
	background-color: rgba(128, 128, 128, 0.26);
}
#stormclipDock #scIconBtn {
	background-color: rgba(128, 128, 128, 0.14);
	border: 1px solid rgba(128, 128, 128, 0.22);
	border-radius: 6px;
	font-size: 13px;
	padding: 0;
}
#stormclipDock #scIconBtn:hover {
	background-color: rgba(128, 128, 128, 0.28);
}
#stormclipDock #scLinkBtn {
	background: transparent;
	border: none;
	color: rgba(180, 188, 200, 0.78);
	font-size: 11px;
	padding: 2px 4px;
}
#stormclipDock #scLinkBtn:hover {
	color: #f87171;
}
#stormclipDock #scPillBtn {
	background-color: rgba(128, 128, 128, 0.14);
	border: 1px solid rgba(128, 128, 128, 0.22);
	border-radius: 5px;
	font-size: 11px;
	font-weight: 600;
	padding: 2px 7px;
}
#stormclipDock #scPillBtn:checked {
	background-color: rgba(225, 29, 72, 0.24);
	border-color: rgba(244, 63, 94, 0.55);
	color: #fda4af;
}
#stormclipDock #scInput, #stormclipDock #scCombo {
	background-color: rgba(0, 0, 0, 0.22);
	border: 1px solid rgba(128, 128, 128, 0.26);
	border-radius: 6px;
	padding: 5px 8px;
}
#stormclipDock #scTargetChip {
	font-size: 11px;
	font-weight: 600;
	padding: 3px 8px;
	border-radius: 10px;
	background-color: rgba(128, 128, 128, 0.14);
	border: 1px solid rgba(128, 128, 128, 0.22);
	color: rgba(180, 188, 200, 0.75);
}
#stormclipDock #scTargetChip[state="live"] {
	background-color: rgba(34, 197, 94, 0.16);
	border-color: rgba(34, 197, 94, 0.4);
	color: #4ade80;
}
#stormclipDock #scTargetChip[state="on"] {
	background-color: rgba(59, 130, 246, 0.16);
	border-color: rgba(59, 130, 246, 0.38);
	color: #93c5fd;
}
#stormclipDock #scTargetChip[state="error"] {
	background-color: rgba(239, 68, 68, 0.18);
	border-color: rgba(239, 68, 68, 0.45);
	color: #fca5a5;
}
#stormclipDock #scCleanCheck {
	font-size: 12px;
	spacing: 6px;
}
#stormclipDock #scCleanTag {
	font-size: 10px;
	font-weight: 600;
	color: rgba(160, 168, 180, 0.72);
}
#stormclipDock #scCleanTag[state="excluded"] {
	color: #fbbf24;
}
#stormclipDock #scLayoutSourceName {
	font-size: 12px;
}
#stormclipDock #scLayoutRole {
	background-color: rgba(0, 0, 0, 0.22);
	border: 1px solid rgba(128, 128, 128, 0.26);
	border-radius: 5px;
	font-size: 11px;
	padding: 2px 6px;
}
#stormclipDock #scDivider {
	background-color: rgba(128, 128, 128, 0.22);
	max-height: 1px;
	border: none;
	margin: 4px 0;
}
)"));
}

void Dock::prepareShutdown()
{
	if (pendingRestreamLink_.has_value()) {
		const bool saved = pendingRestreamLink_->persistedOnDisk ||
				   writePendingStormClipServiceFile(pendingRestreamLink_->serverUrl,
								    pendingRestreamLink_->streamKey);
		if (saved) {
			std::fill(pendingRestreamLink_->streamKey.begin(), pendingRestreamLink_->streamKey.end(), '\0');
			pendingRestreamLink_.reset();
		} else {
			obs_log(LOG_WARNING, "could not save pending Restream key to StormClip service.json on exit");
		}
	}
	shuttingDown_ = true;
	cleanVideoTrack_.detach();
	alive_->store(false);
	if (pollTimer_)
		pollTimer_->stop();
	if (layoutDebounceTimer_)
		layoutDebounceTimer_->stop();
	if (selfTestTimer_)
		selfTestTimer_->stop();
	if (button_)
		button_->setEnabled(false);
	if (connectBtn_)
		connectBtn_->setEnabled(false);
	if (linkRestreamBtn_)
		linkRestreamBtn_->setEnabled(false);
	if (clipBtn_)
		clipBtn_->setEnabled(false);
	if (cleanToggleBtn_)
		cleanToggleBtn_->setEnabled(false);
	if (cleanVideoToggleBtn_)
		cleanVideoToggleBtn_->setEnabled(false);
	if (cleanSourcesBox_)
		cleanSourcesBox_->setEnabled(false);
	if (layoutSourcesBox_)
		layoutSourcesBox_->setEnabled(false);
}

std::string Dock::apiBaseUrl() const
{
	const QString overrideUrl = qEnvironmentVariable("STORMCLIP_API_BASE").trimmed();
	std::string base = overrideUrl.isEmpty() ? std::string(kDefaultApiBase) : overrideUrl.toStdString();
	while (base.size() > 1 && base.back() == '/')
		base.pop_back();
	return base;
}

void Dock::refresh()
{
	if (applying_ || shuttingDown_)
		return;
	if (pendingRestreamLink_.has_value() && !readCurrent().busy) {
		auto pending = std::move(*pendingRestreamLink_);
		pendingRestreamLink_.reset();
		const ServiceOutcome out = applyRestreamService(pending.serverUrl, pending.streamKey);
		if (out == ServiceOutcome::Applied) {
			std::fill(pending.streamKey.begin(), pending.streamKey.end(), '\0');
			accountNote_->setText(tr_("Dock.RestreamLinkedNote").arg(pending.serverName));
		} else if (out == ServiceOutcome::Busy || out == ServiceOutcome::Failed) {
			if (!pending.persistedOnDisk) {
				pending.persistedOnDisk =
					writePendingStormClipServiceFile(pending.serverUrl, pending.streamKey);
			}
			pendingRestreamLink_ = std::move(pending);
			accountNote_->setText(out == ServiceOutcome::Busy ? tr_("Dock.Busy")
									  : tr_("Dock.RestreamFailed"));
		} else {
			std::fill(pending.streamKey.begin(), pending.streamKey.end(), '\0');
			accountNote_->setText(tr_("Dock.RestreamFailed"));
		}
	}
	if (cleanVideoTrack_.attached() && !obs_frontend_streaming_active() && !cleanVideoTrack_.outputActive())
		cleanVideoTrack_.detach();
	const Preset preset = activePreset();
	const Current current = readCurrent();
	if (!lastProfile_.empty() && current.profile != lastProfile_) {
		pendingRestart_ = false;
		cleanPendingRestart_ = false;
		cleanVideoPendingRestart_ = false;
		note_->setText(QString());
		cleanNote_->setText(QString());
		cleanVideoNote_->setText(QString());
	}
	lastProfile_ = current.profile;

	if (current.encoder.id.empty()) {
		status_->setText(tr_("Dock.NoEncoder"));
		detail_->setText(QString());
		setBadgeState(presetBadge_, tr_("Dock.BadgeSetup"), "error");
		button_->setVisible(true);
		button_->setEnabled(false);
		updateHeaderBadge();
		updateCleanAudioUi();
		updateSceneLayoutUi();
		updateCleanVideoUi();
		updateRestreamUi();
		updateClipUi();
		updatePollInterval();
		return;
	}

	const bool activeMatch = current.matches && !pendingRestart_;
	status_->setText(tr_(activeMatch ? "Dock.Matches" : "Dock.Differs"));
	const QString encoderLabel = current.encoder.label.empty()
					     ? tr_(current.encoder.hardware ? "Dock.Hardware" : "Dock.Software")
					     : QString::fromStdString(current.encoder.label);
	detail_->setText(
		tr_("Dock.Preset").arg(preset.maxHeight).arg(preset.videoKbps).arg(preset.keyframeSec).arg(encoderLabel));

	setBadgeState(presetBadge_, tr_(activeMatch ? "Dock.BadgeReady" : "Dock.BadgeSetup"),
		      activeMatch ? "ready" : "setup");
	// Collapse the Apply CTA once the active profile already matches (keeps the dock clean during streams).
	button_->setVisible(!activeMatch);
	button_->setEnabled(!current.busy);

	if (current.busy)
		note_->setText(tr_("Dock.Busy"));
	else if (note_->text() == tr_("Dock.Busy"))
		note_->setText(QString());

	updateHeaderBadge();
	updateCleanAudioUi();
	updateSceneLayoutUi();
	updateCleanVideoUi();
	updateRestreamUi();
	updateClipUi();
	updatePollInterval();
}

void Dock::refreshCleanAudio()
{
	if (applying_ || shuttingDown_)
		return;
	updateCleanAudioUi();
}

void Dock::onSceneLayoutChanged()
{
	if (shuttingDown_ || !layoutDebounceTimer_)
		return;
	layoutDebounceTimer_->start();
}

void Dock::refreshSceneLayoutNow()
{
	if (shuttingDown_)
		return;
	updateSceneLayoutUi();
	syncCleanVideoSource();
	updateCleanVideoUi();
	if (obs_frontend_streaming_active())
		pushSceneLayout(true);
}

void Dock::onStreamingStarting()
{
	if (shuttingDown_ || isSelfTestArmed())
		return;
	cleanVideoEnabled_ = loadCleanVideoEnabled();
	currentLayout_ = readCurrentSceneLayout(roleOverrides_);
	const Current current = readCurrent();
	const CurrentService svc = readCurrentService();
	std::string camSource = pickCleanFacecamSourceName(currentLayout_);
	if (camSource.empty())
		camSource = findFallbackFacecamSourceName(roleOverrides_);
	if (shouldAttachCleanFacecamTrack(cleanVideoEnabled_, current.profile == kProfileName, svc.keyId, camSource)) {
		OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
		cleanVideoTrack_.attachToStreamingOutput(out, camSource, current.encoder);
	} else {
		cleanVideoTrack_.detach();
	}
}

void Dock::detachCleanVideoTrack()
{
	cleanVideoTrack_.detach();
}

void Dock::syncCleanVideoSource()
{
	if (shuttingDown_ || !cleanVideoTrack_.attached())
		return;
	const ResolvedSceneLayout layout = readCurrentSceneLayout(roleOverrides_);
	const std::string cam = pickCleanFacecamSourceName(layout);
	if (!cam.empty())
		cleanVideoTrack_.updateSource(cam);
}

void Dock::updateCleanVideoUi()
{
	if (!cleanVideoStatus_ || !cleanVideoToggleBtn_)
		return;
	const Current current = readCurrent();
	const CurrentService svc = readCurrentService();
	cleanVideoEnabled_ = loadCleanVideoEnabled();
	const CleanVideoBitratePlan plan = cleanVideoBitratePlan(cleanVideoEnabled_);

	cleanVideoToggleBtn_->setText(tr_(cleanVideoEnabled_ ? "Dock.CleanVideoDisable" : "Dock.CleanVideoEnable"));
	cleanVideoToggleBtn_->setEnabled(!current.busy && !applying_ && !current.encoder.id.empty());

	if (!cleanVideoEnabled_) {
		cleanVideoStatus_->setText(tr_("Dock.CleanVideoOffHint")
						   .arg(kCleanFacecamHeight)
						   .arg(kCleanVideoMainKbps)
						   .arg(kCleanFacecamKbps)
						   .arg(kTotalVideoBudgetKbps));
		return;
	}

	if (cleanVideoTrack_.attached() && obs_frontend_streaming_active()) {
		cleanVideoStatus_->setText(tr_("Dock.CleanVideoLive")
						   .arg(QString::fromStdString(cleanVideoTrack_.activeSourceName()))
						   .arg(kCleanFacecamHeight)
						   .arg(plan.facecamKbps));
		return;
	}

	if (current.profile != kProfileName) {
		cleanVideoStatus_->setText(tr_("Dock.CleanVideoProfileHint"));
		return;
	}

	if (svc.keyId.empty()) {
		cleanVideoStatus_->setText(tr_("Dock.CleanVideoRestreamHint"));
		return;
	}

	std::string camSource = pickCleanFacecamSourceName(currentLayout_);
	if (camSource.empty())
		camSource = findFallbackFacecamSourceName(roleOverrides_);
	if (camSource.empty()) {
		cleanVideoStatus_->setText(tr_("Dock.CleanVideoNoCamHint"));
		return;
	}

	cleanVideoStatus_->setText(tr_("Dock.CleanVideoReady")
					   .arg(plan.mainKbps)
					   .arg(plan.facecamKbps)
					   .arg(kTotalVideoBudgetKbps)
					   .arg(QString::fromStdString(camSource)));
}

void Dock::toggleCleanVideo()
{
	if (applying_ || shuttingDown_)
		return;
	applying_ = true;
	cleanVideoToggleBtn_->setEnabled(false);
	const bool wantEnable = !cleanVideoEnabled_;
	Applied res;
	{
		ScopeReset reset{applying_};
		res = setCleanVideoEnabled(wantEnable);
	}
	if (shuttingDown_)
		return;

	cleanVideoPendingRestart_ = res.outcome == Outcome::AppliedAfterRestart ||
				    res.outcome == Outcome::FailedInPlace;
	switch (res.outcome) {
	case Outcome::Applied:
		if (!wantEnable)
			cleanVideoNote_->setText(tr_("Dock.CleanVideoDisabled"));
		else if (res.previousProfile.empty())
			cleanVideoNote_->setText(tr_("Dock.CleanVideoEnabled"));
		else
			cleanVideoNote_->setText(
				tr_("Dock.CleanVideoEnabledKept").arg(QString::fromStdString(res.previousProfile)));
		break;
	case Outcome::AppliedAfterRestart:
		cleanVideoNote_->setText(tr_("Dock.Restart"));
		break;
	case Outcome::Busy:
		cleanVideoNote_->setText(tr_("Dock.Busy"));
		break;
	case Outcome::NoEncoder:
		cleanVideoNote_->setText(tr_("Dock.NoEncoder"));
		break;
	case Outcome::Failed:
		cleanVideoNote_->setText(tr_("Dock.Failed"));
		break;
	case Outcome::FailedInPlace:
		cleanVideoNote_->setText(tr_("Dock.FailedInPlace"));
		break;
	}
	lastProfile_ = readCurrent().profile;
	refresh();
}

void Dock::onStreamingStateChanged(bool streaming)
{
	if (shuttingDown_)
		return;
	if (layoutDebounceTimer_)
		layoutDebounceTimer_->stop();
	updateSceneLayoutUi();
	if (streaming) {
		pushSceneLayout(true, true);
	} else {
		const bool hadLivePush = sentLiveThisStream_ || stopPushPending_;
		sentLiveThisStream_ = false;
		layoutSyncedLive_ = false;
		lastLayoutPushFailed_ = false;
		if (pendingLayoutPush_.has_value() && pendingLayoutPush_->streaming)
			pendingLayoutPush_.reset();
		const bool stopAlreadyInFlight = layoutPushInFlight_ && !layoutPushInFlightStreaming_ &&
						 layoutPushInFlightGen_ == generation_;
		if (hadLivePush && !stopAlreadyInFlight)
			pushSceneLayout(false, true);
		updateSceneLayoutSyncNote();
	}
}

void Dock::updateSceneLayoutSyncNote()
{
	if (!layoutSyncNote_)
		return;
	const bool signedIn = !apiKey_.empty() && !authRejected_;
	if (!signedIn) {
		layoutSyncNote_->setText(tr_("Dock.LayoutSyncConnect"));
		return;
	}
	const bool streaming = !shuttingDown_ && obs_frontend_streaming_active();
	if (!streaming) {
		layoutSyncNote_->setText(tr_(stopPushPending_ ? "Dock.LayoutSyncFailed" : "Dock.LayoutSyncReady"));
	} else if (lastLayoutPushFailed_) {
		layoutSyncNote_->setText(tr_("Dock.LayoutSyncFailed"));
	} else if (layoutSyncedLive_) {
		layoutSyncNote_->setText(tr_("Dock.LayoutSyncLive"));
	} else {
		layoutSyncNote_->setText(tr_("Dock.LayoutSyncReady"));
	}
}

void Dock::updateSceneLayoutUi()
{
	if (!layoutBadge_ || !layoutStatus_ || !layoutSourcesBox_ || !layoutSourcesLayout_)
		return;

	currentLayout_ = readCurrentSceneLayout(roleOverrides_);

	const char *badgeKey = "Dock.LayoutBadgeFit";
	const char *badgeState = "";
	if (currentLayout_.mode == "stacked") {
		badgeKey = "Dock.LayoutBadgeStacked";
		badgeState = "ready";
	} else if (currentLayout_.mode == "crop") {
		badgeKey = "Dock.LayoutBadgeCrop";
		badgeState = "ready";
	}
	setBadgeState(layoutBadge_, tr_(badgeKey), badgeState);

	if (currentLayout_.scene.empty()) {
		layoutStatus_->setText(tr_("Dock.LayoutNoScene"));
	} else {
		const QString sceneName = QString::fromStdString(currentLayout_.scene);
		QString camName;
		QString screenName;
		for (const ResolvedSourceInfo &s : currentLayout_.sources) {
			if (camName.isEmpty() && s.effectiveRole == VideoSourceRole::Cam && !s.occluded)
				camName = QString::fromStdString(s.name);
			if (screenName.isEmpty() && s.effectiveRole == VideoSourceRole::Screen)
				screenName = QString::fromStdString(s.name);
		}
		if (currentLayout_.mode == "stacked") {
			if (!screenName.isEmpty())
				layoutStatus_->setText(
					tr_("Dock.LayoutSummaryStacked").arg(sceneName, camName, screenName));
			else
				layoutStatus_->setText(tr_("Dock.LayoutSummaryStackedCam").arg(sceneName, camName));
		} else if (currentLayout_.mode == "crop") {
			layoutStatus_->setText(tr_("Dock.LayoutSummaryCrop").arg(sceneName, camName));
		} else {
			layoutStatus_->setText(tr_("Dock.LayoutSummaryFit").arg(sceneName));
		}
	}

	updateSceneLayoutSyncNote();

	ScopeReset guard{updatingLayoutSources_};
	updatingLayoutSources_ = true;
	while (QLayoutItem *item = layoutSourcesLayout_->takeAt(0)) {
		if (QWidget *w = item->widget()) {
			w->hide();
			w->setParent(nullptr);
			w->deleteLater();
		}
		delete item;
	}

	if (currentLayout_.sources.empty()) {
		auto *empty = new QLabel(tr_("Dock.LayoutNoSources"), layoutSourcesBox_);
		empty->setObjectName(QStringLiteral("scHint"));
		empty->setWordWrap(true);
		layoutSourcesLayout_->addWidget(empty);
	} else {
		auto *hdr = new QLabel(tr_("Dock.LayoutSourcesLabel"), layoutSourcesBox_);
		hdr->setObjectName(QStringLiteral("scHint"));
		hdr->setWordWrap(true);
		layoutSourcesLayout_->addWidget(hdr);

		for (const ResolvedSourceInfo &src : currentLayout_.sources) {
			auto *row = new QWidget(layoutSourcesBox_);
			auto *rowLayout = new QHBoxLayout(row);
			rowLayout->setContentsMargins(0, 0, 0, 0);
			rowLayout->setSpacing(6);

			auto *nameLabel = new QLabel(QString::fromStdString(src.name), row);
			nameLabel->setObjectName(QStringLiteral("scLayoutSourceName"));
			nameLabel->setToolTip(QString::fromStdString(src.sourceId));

			const VideoSourceRole autoRole =
				src.overrideRole == VideoSourceRole::Auto
					? src.effectiveRole
					: classifyVideoRole(src.sourceId, src.name, src.rect, VideoSourceRole::Auto);
			const char *autoKey = "Dock.LayoutRoleAutoIgnore";
			if (autoRole == VideoSourceRole::Cam)
				autoKey = "Dock.LayoutRoleAutoCam";
			else if (autoRole == VideoSourceRole::Screen)
				autoKey = "Dock.LayoutRoleAutoScreen";

			auto *roleCombo = new QComboBox(row);
			roleCombo->setObjectName(QStringLiteral("scLayoutRole"));
			roleCombo->addItem(tr_(autoKey), static_cast<int>(VideoSourceRole::Auto));
			roleCombo->addItem(tr_("Dock.LayoutRoleCam"), static_cast<int>(VideoSourceRole::Cam));
			roleCombo->addItem(tr_("Dock.LayoutRoleScreen"), static_cast<int>(VideoSourceRole::Screen));
			roleCombo->addItem(tr_("Dock.LayoutRoleIgnore"), static_cast<int>(VideoSourceRole::Ignore));

			int selectedIdx = 0;
			for (int i = 0; i < roleCombo->count(); ++i) {
				if (roleCombo->itemData(i).toInt() == static_cast<int>(src.overrideRole)) {
					selectedIdx = i;
					break;
				}
			}
			roleCombo->setCurrentIndex(selectedIdx);

			rowLayout->addWidget(nameLabel, 1);
			rowLayout->addWidget(roleCombo);
			layoutSourcesLayout_->addWidget(row);

			const std::string nameCopy = src.name;
			connect(roleCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
				[this, nameCopy, roleCombo](int idx) {
					if (updatingLayoutSources_ || shuttingDown_ || idx < 0)
						return;
					const auto chosen =
						static_cast<VideoSourceRole>(roleCombo->itemData(idx).toInt());
					if (chosen == VideoSourceRole::Auto)
						roleOverrides_.erase(nameCopy);
					else
						roleOverrides_[nameCopy] = chosen;
					if (!isSelfTestArmed()) {
						if (!saveSceneRoleOverrides(roleOverrides_))
							layoutNote_->setText(tr_("Dock.LayoutRoleSaveFailed"));
						else if (layoutNote_->text() == tr_("Dock.LayoutRoleSaveFailed"))
							layoutNote_->setText(QString());
					}
					// Defer rebuilding rows until after QComboBox::currentIndexChanged unwinds.
					QMetaObject::invokeMethod(this, "refreshSceneLayoutNow", Qt::QueuedConnection);
				});
		}
	}
	layoutSourcesBox_->setVisible(true);
}

void Dock::clearPendingStop()
{
	stopPushPending_ = false;
	pendingStopRestreamKeyId_.clear();
	pendingStopKeyPrefix_.clear();
}

void Dock::preservePendingStop()
{
	if (!sentLiveThisStream_ && !(pendingLayoutPush_.has_value() && !pendingLayoutPush_->streaming))
		return;
	const std::string keyPrefix = extractApiKeyPrefix(apiKey_);
	const std::string keyId = !activeStreamRestreamKeyId_.empty() ? activeStreamRestreamKeyId_
								      : pendingStopRestreamKeyId_;
	if (keyId.empty() && keyPrefix.empty())
		return;
	stopPushPending_ = true;
	pendingStopRestreamKeyId_ = keyId;
	pendingStopKeyPrefix_ = keyPrefix;
}

void Dock::pushSceneLayout(bool streaming, bool force)
{
	if (shuttingDown_ || isSelfTestArmed() || apiKey_.empty() || authRejected_)
		return;

	// Serialize PUT /v1/live/layout requests so a quick stop->start never arrives out of order on the server.
	if (layoutPushInFlight_) {
		const bool keepForce = force || (pendingLayoutPush_.has_value() && pendingLayoutPush_->force);
		pendingLayoutPush_ = PendingLayoutPush{streaming, keepForce};
		return;
	}

	std::string keyId;
	if (streaming) {
		const CurrentService svc = readCurrentService();
		keyId = svc.keyId;
		activeStreamRestreamKeyId_ = keyId;
		clearPendingStop();
	} else {
		keyId = !activeStreamRestreamKeyId_.empty() ? activeStreamRestreamKeyId_ : pendingStopRestreamKeyId_;
		activeStreamRestreamKeyId_.clear();
	}

	const std::string sig = layoutSignature(currentLayout_, streaming, keyId);
	if (!force && !lastLayoutPushFailed_ && sig == lastLayoutSignature_)
		return;

	const uint64_t gen = generation_;
	const uint64_t seq = ++layoutSeq_;
	const std::string sentKeyPrefix = extractApiKeyPrefix(apiKey_);
	if (streaming)
		sentLiveThisStream_ = true;
	layoutPushInFlight_ = true;
	layoutPushInFlightStreaming_ = streaming;
	layoutPushInFlightGen_ = gen;
	QPointer<Dock> self(this);
	auto alive = alive_;

	HttpRequest req;
	req.method = "PUT";
	req.url = apiBaseUrl() + "/v1/live/layout";
	req.bearerToken = apiKey_;
	req.body = buildLayoutBody(currentLayout_, streaming, keyId);

	httpSend(std::move(req), [self, alive, gen, seq, sig, streaming, keyId, sentKeyPrefix](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, seq, sig, streaming, keyId, sentKeyPrefix, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->layoutSeq_ != seq)
					return;
				// Clear in-flight state even across account resets so the next session's queued
				// layout PUT runs strictly after this HTTP request completes.
				self->layoutPushInFlight_ = false;
				self->layoutPushInFlightStreaming_ = false;
				self->layoutPushInFlightGen_ = 0;
				if (self->generation_ == gen) {
					if (resp.status == 401 || resp.status == 403) {
						if (!streaming) {
							self->stopPushPending_ = true;
							self->pendingStopRestreamKeyId_ = keyId;
							self->pendingStopKeyPrefix_ = sentKeyPrefix;
						}
						self->handleAuthRejected();
						return;
					}
					if (resp.error.empty() && resp.status == 200) {
						self->lastLayoutSignature_ = sig;
						self->lastLayoutPushFailed_ = false;
						self->clearPendingStop();
						self->lastLayoutSentMs_ = monotonicMs();
						self->layoutSyncedLive_ = streaming;
					} else {
						self->lastLayoutPushFailed_ = streaming;
						if (!streaming) {
							self->stopPushPending_ = true;
							self->pendingStopRestreamKeyId_ = keyId;
							self->pendingStopKeyPrefix_ = sentKeyPrefix;
						}
						self->lastLayoutSentMs_ = monotonicMs();
						if (!resp.error.empty()) {
							obs_log(LOG_WARNING, "scene layout sync error: %s",
								redactSecrets(resp.error).c_str());
						} else {
							obs_log(LOG_WARNING, "scene layout sync HTTP %d", resp.status);
						}
					}
					self->updateSceneLayoutSyncNote();
				} else if (!streaming) {
					if (resp.error.empty() && resp.status == 200) {
						if (self->stopPushPending_ &&
						    self->pendingStopRestreamKeyId_ == keyId &&
						    self->pendingStopKeyPrefix_ == sentKeyPrefix) {
							self->clearPendingStop();
							if (self->pendingLayoutPush_.has_value() &&
							    !self->pendingLayoutPush_->streaming)
								self->pendingLayoutPush_.reset();
							self->updateSceneLayoutSyncNote();
						}
					} else {
						const bool signedOut = self->apiKey_.empty() || self->authRejected_;
						const bool sameOfflineAccount =
							!signedOut && !obs_frontend_streaming_active() &&
							!self->sentLiveThisStream_ &&
							matchesAccountIdentity(keyId, sentKeyPrefix, self->apiKey_,
									       self->restreamView_);
						if ((!keyId.empty() || !sentKeyPrefix.empty()) &&
						    (signedOut || sameOfflineAccount)) {
							self->stopPushPending_ = true;
							self->pendingStopRestreamKeyId_ = keyId;
							self->pendingStopKeyPrefix_ = sentKeyPrefix;
							self->lastLayoutSentMs_ = monotonicMs();
							self->updateSceneLayoutSyncNote();
						}
					}
				}
				if (self->pendingLayoutPush_.has_value()) {
					const PendingLayoutPush next = *self->pendingLayoutPush_;
					self->pendingLayoutPush_.reset();
					if (next.streaming) {
						if (!obs_frontend_streaming_active())
							return;
						self->currentLayout_ = readCurrentSceneLayout(self->roleOverrides_);
					}
					self->pushSceneLayout(next.streaming, next.force);
				}
			},
			Qt::QueuedConnection);
	});
}

void Dock::updateCleanAudioUi()
{
	if (!cleanBadge_ || !cleanStatus_ || !cleanToggleBtn_ || !cleanSourcesBox_ || !cleanSourcesLayout_)
		return;

	const CleanAudioState st = readCleanAudio();
	cleanStreamTrack_ = st.streamTrack;
	cleanAudioTrack_ = st.cleanTrack;
	cleanAudioEnabled_ = st.enabled;

	const bool activeOn = st.enabled && !cleanPendingRestart_;
	setBadgeState(cleanBadge_, tr_(activeOn ? "Dock.BadgeOn" : "Dock.BadgeOff"), activeOn ? "ready" : "");
	cleanToggleBtn_->setText(tr_(st.enabled ? "Dock.CleanAudioDisable" : "Dock.CleanAudioEnable"));
	cleanToggleBtn_->setEnabled(!st.busy && !applying_);

	if (!st.onStormClipProfile) {
		cleanStatus_->setText(tr_("Dock.CleanAudioProfileHint"));
		cleanSourcesBox_->setVisible(false);
		return;
	}

	if (!st.enabled) {
		cleanStatus_->setText(tr_("Dock.CleanAudioOffHint").arg(st.cleanKbps));
		cleanSourcesBox_->setVisible(false);
		return;
	}

	int excludedCount = 0;
	for (const AudioSourceEntry &src : st.sources) {
		if (src.excludedFromClips)
			excludedCount++;
	}
	if (excludedCount > 0) {
		cleanStatus_->setText(tr_(excludedCount == 1 ? "Dock.CleanAudioActiveOne" : "Dock.CleanAudioActiveMany")
					      .arg(st.cleanTrack)
					      .arg(st.cleanKbps)
					      .arg(excludedCount));
	} else {
		cleanStatus_->setText(tr_("Dock.CleanAudioActivePick").arg(st.cleanTrack).arg(st.cleanKbps));
	}

	ScopeReset guard{updatingCleanSources_};
	updatingCleanSources_ = true;
	while (QLayoutItem *item = cleanSourcesLayout_->takeAt(0)) {
		if (QWidget *w = item->widget()) {
			w->hide();
			w->setParent(nullptr);
			w->deleteLater();
		}
		delete item;
	}

	if (st.sources.empty()) {
		auto *empty = new QLabel(tr_("Dock.CleanAudioNoSources"), cleanSourcesBox_);
		empty->setObjectName(QStringLiteral("scHint"));
		empty->setWordWrap(true);
		cleanSourcesLayout_->addWidget(empty);
	} else {
		auto *hdr = new QLabel(tr_("Dock.CleanAudioSourcesLabel"), cleanSourcesBox_);
		hdr->setObjectName(QStringLiteral("scHint"));
		hdr->setWordWrap(true);
		cleanSourcesLayout_->addWidget(hdr);

		for (const AudioSourceEntry &src : st.sources) {
			auto *row = new QWidget(cleanSourcesBox_);
			auto *rowLayout = new QHBoxLayout(row);
			rowLayout->setContentsMargins(0, 0, 0, 0);
			rowLayout->setSpacing(6);

			auto *cb = new QCheckBox(QString::fromStdString(src.name), row);
			cb->setObjectName(QStringLiteral("scCleanCheck"));
			cb->setChecked(src.excludedFromClips);

			auto *tag = new QLabel(tr_(audioSourceTagKey(src.onStreamTrack, src.excludedFromClips)), row);
			tag->setObjectName(QStringLiteral("scCleanTag"));
			if (src.excludedFromClips)
				tag->setProperty("state", QStringLiteral("excluded"));

			rowLayout->addWidget(cb, 1);
			rowLayout->addWidget(tag);
			cleanSourcesLayout_->addWidget(row);

			const std::string nameCopy = src.name;
			connect(cb, &QCheckBox::toggled, this, [this, nameCopy](bool checked) {
				if (updatingCleanSources_ || shuttingDown_)
					return;
				if (!setAudioSourceExcludedFromClips(nameCopy, cleanStreamTrack_, cleanAudioTrack_,
								     checked)) {
					cleanNote_->setText(tr_("Dock.CleanAudioSourceFailed"));
				} else if (cleanNote_->text() == tr_("Dock.CleanAudioSourceFailed")) {
					cleanNote_->setText(QString());
				}
				// Defer rebuilding rows until after QCheckBox::toggled unwinds.
				QMetaObject::invokeMethod(this, "refreshCleanAudio", Qt::QueuedConnection);
			});
		}
	}
	cleanSourcesBox_->setVisible(true);
}

void Dock::toggleCleanAudio()
{
	if (applying_ || shuttingDown_)
		return;
	applying_ = true;
	cleanToggleBtn_->setEnabled(false);
	const bool wantEnable = !cleanAudioEnabled_;
	CleanAudioResult res;
	{
		ScopeReset reset{applying_};
		res = setCleanAudioEnabled(wantEnable);
	}
	if (shuttingDown_)
		return;

	cleanPendingRestart_ = res.outcome == CleanAudioOutcome::AppliedAfterRestart ||
			       res.outcome == CleanAudioOutcome::FailedInPlace;
	switch (res.outcome) {
	case CleanAudioOutcome::Applied:
		if (!wantEnable)
			cleanNote_->setText(tr_("Dock.CleanAudioDisabled"));
		else if (res.previousProfile.empty())
			cleanNote_->setText(tr_("Dock.CleanAudioEnabled"));
		else
			cleanNote_->setText(
				tr_("Dock.CleanAudioEnabledKept").arg(QString::fromStdString(res.previousProfile)));
		break;
	case CleanAudioOutcome::AppliedAfterRestart:
		cleanNote_->setText(tr_("Dock.Restart"));
		break;
	case CleanAudioOutcome::Busy:
		cleanNote_->setText(tr_("Dock.Busy"));
		break;
	case CleanAudioOutcome::Failed:
		cleanNote_->setText(tr_("Dock.Failed"));
		break;
	case CleanAudioOutcome::FailedInPlace:
		cleanNote_->setText(tr_("Dock.FailedInPlace"));
		break;
	}
	lastProfile_ = readCurrent().profile;
	refresh();
}

void Dock::updateHeaderBadge()
{
	const bool obsStreaming = !shuttingDown_ && obs_frontend_streaming_active();
	if (obsStreaming || (restreamView_ && restreamView_->live)) {
		headerBadge_->setVisible(true);
		setBadgeState(headerBadge_, tr_("Dock.BadgeLive"), "live");
		return;
	}
	if (!apiKey_.empty() && !authRejected_) {
		headerBadge_->setVisible(true);
		setBadgeState(headerBadge_, tr_("Dock.BadgeConnected"), "ready");
		return;
	}
	headerBadge_->setVisible(false);
}

void Dock::updatePollInterval()
{
	if (!pollTimer_ || shuttingDown_)
		return;
	if (apiKey_.empty() || authRejected_) {
		pollTimer_->stop();
		return;
	}
	const bool liveNow = obs_frontend_streaming_active() || (restreamView_ && restreamView_->live);
	const int targetMs = liveNow ? kPollLiveMs : kPollIdleMs;
	if (!pollTimer_->isActive() || pollTimer_->interval() != targetMs)
		pollTimer_->start(targetMs);
}

void Dock::loadAccount()
{
	if (shuttingDown_)
		return;
	// Keep isolated self-tests strictly offline and away from the developer's OS keychain unless overridden.
	if (isSelfTestArmed() && qEnvironmentVariable("STORMCLIP_API_BASE").trimmed().isEmpty()) {
		updateAccountUi();
		updateSceneLayoutUi();
		return;
	}
	roleOverrides_ = loadSceneRoleOverrides();
	apiKey_ = loadApiKey();
	updateAccountUi();
	updateSceneLayoutUi();
	if (!apiKey_.empty()) {
		syncCloud();
		if (obs_frontend_streaming_active())
			pushSceneLayout(true, true);
	}
}

void Dock::updateAccountUi()
{
	const bool canDisconnect = !apiKey_.empty();
	const bool signedIn = canDisconnect && !authRejected_;
	connectPane_->setVisible(!canDisconnect);
	connectedPane_->setVisible(canDisconnect);
	disconnectBtn_->setVisible(canDisconnect);
	disconnectBtn_->setEnabled(!linkingRestream_);
	refreshBtn_->setVisible(signedIn);
	clipCard_->setVisible(signedIn);
	connectBtn_->setEnabled(!connecting_);
	connectBtn_->setText(tr_(connecting_ ? "Dock.Connecting" : "Dock.Connect"));
	updateRestreamUi();
	updateClipUi();
	updatePollInterval();
}

void Dock::updateRestreamUi()
{
	if (apiKey_.empty())
		return;

	if (authRejected_) {
		restreamStatus_->setText(tr_("Dock.AuthFailed"));
		targetsRow_->setVisible(false);
		restreamControls_->setVisible(false);
		titleRow_->setVisible(false);
		return;
	}

	if (!restreamView_) {
		restreamStatus_->setText(tr_("Dock.Connecting"));
		targetsRow_->setVisible(false);
		restreamControls_->setVisible(false);
		titleRow_->setVisible(false);
		return;
	}

	const RestreamView &view = *restreamView_;
	if (view.locked) {
		restreamStatus_->setText(tr_("Dock.RestreamLocked"));
		targetsRow_->setVisible(false);
		restreamControls_->setVisible(false);
		titleRow_->setVisible(false);
		return;
	}

	if (!view.error.empty()) {
		restreamStatus_->setText(QString::fromStdString(view.error));
	} else if (view.live) {
		restreamStatus_->setText(view.kbps > 0 ? tr_("Dock.RestreamLive").arg(view.kbps)
						       : tr_("Dock.RestreamLiveSimple"));
	} else if (view.relay) {
		restreamStatus_->setText(tr_("Dock.RestreamReady"));
	} else {
		restreamStatus_->setText(tr_("Dock.RestreamOffline"));
	}

	// Rebuild compact destination chips (Twitch, Kick, YouTube)
	while (QLayoutItem *item = targetsLayout_->takeAt(0)) {
		delete item->widget();
		delete item;
	}
	int chipCount = 0;
	for (const auto &target : view.targets) {
		auto *chip = new QLabel(targetsRow_);
		chip->setObjectName(QStringLiteral("scTargetChip"));
		const QString label = QString::fromStdString(target.name.empty() ? target.platform : target.name);
		const char *chipState = "off";
		QString dot = QStringLiteral("\u25CB"); // hollow dot
		if (target.status == "live") {
			chipState = "live";
			dot = QStringLiteral("\u25CF");
		} else if (target.status == "error" || !target.error.empty()) {
			chipState = "error";
			dot = QStringLiteral("\u25CF");
		} else if (target.saved && target.on) {
			chipState = "on";
			dot = QStringLiteral("\u25CF");
		}
		chip->setText(QStringLiteral("%1 %2").arg(dot, label));
		chip->setProperty("state", QString::fromLatin1(chipState));
		if (!target.error.empty())
			chip->setToolTip(QString::fromStdString(target.error));
		else if (!target.info.sentError.empty())
			chip->setToolTip(QString::fromStdString(target.info.sentError));
		else if (!target.channelName.empty())
			chip->setToolTip(QString::fromStdString(target.channelName));
		targetsLayout_->addWidget(chip);
		++chipCount;
	}
	targetsLayout_->addStretch(1);
	targetsRow_->setVisible(chipCount > 0);

	// Populate server list preserving user's choice when possible
	const QString prevUrl = serverCombo_->currentData().toString();
	const CurrentService svc = readCurrentService();
	serverCombo_->blockSignals(true);
	serverCombo_->clear();
	int matchIndex = -1;
	int prevIndex = -1;
	for (int i = 0; i < static_cast<int>(view.servers.size()); ++i) {
		const auto &choice = view.servers[static_cast<size_t>(i)];
		const QString url = QString::fromStdString(choice.url);
		serverCombo_->addItem(QString::fromStdString(choice.name), url);
		if (normalizeRtmpUrl(choice.url) == normalizeRtmpUrl(svc.server))
			matchIndex = i;
		if (!prevUrl.isEmpty() && url == prevUrl)
			prevIndex = i;
	}
	if (prevIndex >= 0)
		serverCombo_->setCurrentIndex(prevIndex);
	else if (matchIndex >= 0)
		serverCombo_->setCurrentIndex(matchIndex);
	serverCombo_->blockSignals(false);
	serverCombo_->setVisible(view.servers.size() > 1);

	restreamControls_->setVisible(!view.servers.empty());
	onServerSelectionChanged();

	titleRow_->setVisible(true);
	if (!titleEdited_ && !titleInput_->hasFocus()) {
		titleInput_->setText(QString::fromStdString(view.title));
	}
	setTitleBtn_->setEnabled(!savingTitle_);
}

void Dock::onServerSelectionChanged()
{
	if (!restreamView_ || restreamView_->locked || restreamView_->servers.empty())
		return;
	const RestreamView &view = *restreamView_;
	const Current current = readCurrent();
	const CurrentService svc = readCurrentService();
	const QString selectedUrl = serverCombo_->currentData().toString();
	const QString selectedName = serverCombo_->currentText();

	const bool keyMatches = current.profile == kProfileName &&
				matchesRestreamService(svc.type, svc.server, svc.keyId, view);
	const bool exactServer = keyMatches &&
				 normalizeRtmpUrl(svc.server) == normalizeRtmpUrl(selectedUrl.toStdString());

	if (exactServer) {
		const std::string serverName = matchingServerName(svc.server, view);
		linkedLabel_->setText(tr_("Dock.RestreamLinked").arg(QString::fromStdString(serverName)));
		linkedLabel_->setVisible(true);
		linkRestreamBtn_->setVisible(false);
	} else {
		linkedLabel_->setVisible(false);
		linkRestreamBtn_->setVisible(true);
		linkRestreamBtn_->setEnabled(!linkingRestream_ && !current.busy);
		if (linkingRestream_)
			linkRestreamBtn_->setText(tr_("Dock.RestreamLinking"));
		else if (keyMatches)
			linkRestreamBtn_->setText(tr_("Dock.RestreamSwitch").arg(selectedName));
		else
			linkRestreamBtn_->setText(tr_("Dock.RestreamLink"));
	}
}

void Dock::updateClipUi()
{
	if (apiKey_.empty())
		return;
	clipBtn_->setText(clipping_ ? tr_("Dock.ClipBusy") : tr_("Dock.ClipNow").arg(clipMinutes_));
	const bool canClip = !clipping_ && (activeRecording_.has_value() || obs_frontend_streaming_active() ||
					    (restreamView_ && restreamView_->live));
	clipBtn_->setEnabled(canClip);
	if (!clipping_ && clipNote_->text().isEmpty()) {
		clipNote_->setText(activeRecording_.has_value() ? tr_("Dock.ClipReady") : tr_("Dock.ClipOffline"));
	} else if (!clipping_ && activeRecording_.has_value() && clipNote_->text() == tr_("Dock.ClipOffline")) {
		clipNote_->setText(tr_("Dock.ClipReady"));
	} else if (!clipping_ && !activeRecording_.has_value() && clipNote_->text() == tr_("Dock.ClipReady")) {
		clipNote_->setText(tr_("Dock.ClipOffline"));
	}
}

void Dock::setClipMinutes(int minutes)
{
	clipMinutes_ = minutes;
	clipMin1Btn_->setChecked(minutes == 1);
	clipMin2Btn_->setChecked(minutes == 2);
	clipMin5Btn_->setChecked(minutes == 5);
	updateClipUi();
}

void Dock::connectAccount()
{
	if (connecting_ || shuttingDown_)
		return;
	const std::string key = apiKeyInput_->text().trimmed().toStdString();
	if (!isPlausibleApiKey(key)) {
		accountNote_->setText(tr_("Dock.InvalidKey"));
		return;
	}

	connecting_ = true;
	accountNote_->setText(QString());
	updateAccountUi();

	const uint64_t gen = ++generation_;
	QPointer<Dock> self(this);
	auto alive = alive_;
	HttpRequest req;
	req.method = "GET";
	req.url = apiBaseUrl() + "/v1/restream";
	req.bearerToken = key;

	httpSend(std::move(req), [self, alive, gen, key](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, key, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen)
					return;
				self->connecting_ = false;
				if (!resp.error.empty()) {
					obs_log(LOG_WARNING, "account connect network error: %s",
						redactSecrets(resp.error).c_str());
					self->accountNote_->setText(
						tr_("Dock.NetworkFailed").arg(QString::fromStdString(resp.error)));
					self->updateAccountUi();
					return;
				}
				if (resp.status == 401 || resp.status == 403) {
					self->accountNote_->setText(tr_("Dock.AuthFailed"));
					self->updateAccountUi();
					return;
				}
				// 200 (RestreamView or {locked:true}) or 404 (valid account without restream enabled)
				// both confirm the API key is authenticated; verify 404 via /v1/live before accepting.
				if (resp.status == 200) {
					auto view = parseRestreamView(resp.body);
					if (!view) {
						self->accountNote_->setText(
							tr_("Dock.NetworkFailed").arg(QStringLiteral("bad response")));
						self->updateAccountUi();
						return;
					}
					if (!saveApiKey(key)) {
						self->accountNote_->setText(tr_("Dock.KeychainFailed"));
						self->updateAccountUi();
						return;
					}
					self->apiKey_ = key;
					self->apiKeyInput_->clear();
					self->restreamView_ = std::move(*view);
					self->accountNote_->setText(QString());
					self->updateAccountUi();
					self->updateSceneLayoutSyncNote();
					self->updateHeaderBadge();
					self->fetchLiveRecordings();
					if (obs_frontend_streaming_active()) {
						if (self->stopPushPending_ &&
						    !matchesAccountIdentity(self->pendingStopRestreamKeyId_,
									    self->pendingStopKeyPrefix_, key,
									    self->restreamView_))
							self->clearPendingStop();
						self->pushSceneLayout(true, true);
					} else if (self->stopPushPending_) {
						// Never replay a previous account's pending stop onto a different account.
						if (matchesAccountIdentity(self->pendingStopRestreamKeyId_,
									   self->pendingStopKeyPrefix_, key,
									   self->restreamView_)) {
							self->pushSceneLayout(false, true);
						} else {
							self->clearPendingStop();
							self->updateSceneLayoutSyncNote();
						}
					}
					return;
				}
				if (resp.status == 404) {
					// Key may still be valid on an account without restream enabled; check /v1/live.
					HttpRequest liveReq;
					liveReq.method = "GET";
					liveReq.url = self->apiBaseUrl() + "/v1/live";
					liveReq.bearerToken = key;
					self->connecting_ = true;
					self->updateAccountUi();
					httpSend(std::move(liveReq), [self, alive, gen, key](HttpResponse liveResp) {
						if (!alive->load())
							return;
						QMetaObject::invokeMethod(
							qApp,
							[self, alive, gen, key, liveResp = std::move(liveResp)]() {
								if (!self || !alive->load() || self->shuttingDown_ ||
								    self->generation_ != gen)
									return;
								self->connecting_ = false;
								if (liveResp.status == 200) {
									if (!saveApiKey(key)) {
										self->accountNote_->setText(
											tr_("Dock.KeychainFailed"));
										self->updateAccountUi();
										return;
									}
									self->apiKey_ = key;
									self->apiKeyInput_->clear();
									++self->restreamSeq_;
									++self->liveSeq_;
									RestreamView locked;
									locked.locked = true;
									self->restreamView_ = locked;
									if (auto recs =
										    parseLiveRecordings(liveResp.body))
										self->activeRecording_ =
											pickActiveRecording(*recs);
									self->accountNote_->setText(QString());
									self->updateAccountUi();
									self->updateSceneLayoutSyncNote();
									self->updateHeaderBadge();
									if (obs_frontend_streaming_active()) {
										if (self->stopPushPending_ &&
										    !matchesAccountIdentity(
											    self->pendingStopRestreamKeyId_,
											    self->pendingStopKeyPrefix_,
											    key, self->restreamView_))
											self->clearPendingStop();
										self->pushSceneLayout(true, true);
									} else if (self->stopPushPending_) {
										// Non-restream account: only retry an unkeyed stop owned by this key.
										if (matchesAccountIdentity(
											    self->pendingStopRestreamKeyId_,
											    self->pendingStopKeyPrefix_,
											    key, self->restreamView_)) {
											self->pushSceneLayout(false,
													      true);
										} else {
											self->clearPendingStop();
											self->updateSceneLayoutSyncNote();
										}
									}
									return;
								}
								if (!liveResp.error.empty()) {
									self->accountNote_->setText(
										tr_("Dock.NetworkFailed")
											.arg(QString::fromStdString(
												liveResp.error)));
								} else if (liveResp.status == 401 ||
									   liveResp.status == 403) {
									self->accountNote_->setText(
										tr_("Dock.AuthFailed"));
								} else {
									const std::string err =
										parseErrorMessage(liveResp.body);
									self->accountNote_->setText(
										err.empty()
											? tr_("Dock.NetworkFailed")
												  .arg(QString("HTTP %1")
													       .arg(liveResp.status))
											: QString::fromStdString(err));
								}
								self->updateAccountUi();
							},
							Qt::QueuedConnection);
					});
					return;
				}
				const std::string err = parseErrorMessage(resp.body);
				self->accountNote_->setText(
					err.empty() ? tr_("Dock.NetworkFailed").arg(QString("HTTP %1").arg(resp.status))
						    : QString::fromStdString(err));
				self->updateAccountUi();
			},
			Qt::QueuedConnection);
	});
}

void Dock::resetAccountSession(const QString &accountMessage)
{
	preservePendingStop();
	++generation_;
	++restreamSeq_;
	++liveSeq_;
	std::fill(apiKey_.begin(), apiKey_.end(), '\0');
	apiKey_.clear();
	lastLayoutSignature_.clear();
	activeStreamRestreamKeyId_.clear();
	pendingLayoutPush_.reset();
	lastLayoutSentMs_ = 0;
	sentLiveThisStream_ = false;
	layoutSyncedLive_ = false;
	lastLayoutPushFailed_ = false;
	if (pendingRestreamLink_.has_value()) {
		const bool saved = pendingRestreamLink_->persistedOnDisk ||
				   writePendingStormClipServiceFile(pendingRestreamLink_->serverUrl,
								    pendingRestreamLink_->streamKey);
		if (saved) {
			std::fill(pendingRestreamLink_->streamKey.begin(), pendingRestreamLink_->streamKey.end(), '\0');
			pendingRestreamLink_.reset();
		}
	}
	restreamView_.reset();
	activeRecording_.reset();
	titleEdited_ = false;
	connecting_ = false;
	linkingRestream_ = false;
	savingTitle_ = false;
	clipping_ = false;
	authRejected_ = false;
	accountNote_->setText(accountMessage);
	clipNote_->setText(QString());
	updateAccountUi();
	updateSceneLayoutSyncNote();
	updateHeaderBadge();
}

void Dock::handleAuthRejected()
{
	if (clearApiKey()) {
		resetAccountSession(tr_("Dock.AuthFailed"));
		return;
	}
	preservePendingStop();
	++generation_;
	++restreamSeq_;
	++liveSeq_;
	authRejected_ = true;
	lastLayoutSignature_.clear();
	activeStreamRestreamKeyId_.clear();
	pendingLayoutPush_.reset();
	lastLayoutSentMs_ = 0;
	sentLiveThisStream_ = false;
	layoutSyncedLive_ = false;
	lastLayoutPushFailed_ = false;
	restreamView_.reset();
	activeRecording_.reset();
	titleEdited_ = false;
	connecting_ = false;
	linkingRestream_ = false;
	savingTitle_ = false;
	clipping_ = false;
	accountNote_->setText(tr_("Dock.DisconnectFailed"));
	clipNote_->setText(QString());
	updateAccountUi();
	updateSceneLayoutSyncNote();
	updateHeaderBadge();
}

void Dock::disconnectAccount()
{
	if (shuttingDown_ || linkingRestream_)
		return;
	if (!clearApiKey()) {
		accountNote_->setText(tr_("Dock.DisconnectFailed"));
		return;
	}
	resetAccountSession(QString());
}

void Dock::syncCloud()
{
	if (shuttingDown_ || apiKey_.empty() || authRejected_)
		return;
	const uint64_t gen = generation_;
	const uint64_t seq = ++restreamSeq_;
	QPointer<Dock> self(this);
	auto alive = alive_;

	HttpRequest req;
	req.method = "GET";
	req.url = apiBaseUrl() + "/v1/restream";
	req.bearerToken = apiKey_;

	httpSend(std::move(req), [self, alive, gen, seq](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, seq, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen ||
				    self->restreamSeq_ != seq)
					return;
				if (!resp.error.empty()) {
					obs_log(LOG_WARNING, "restream sync error: %s",
						redactSecrets(resp.error).c_str());
					return;
				}
				if (resp.status == 401 || resp.status == 403) {
					self->handleAuthRejected();
					return;
				}
				if (resp.status == 200) {
					if (auto view = parseRestreamView(resp.body)) {
						self->restreamView_ = std::move(*view);
						self->updateRestreamUi();
						self->updateHeaderBadge();
						self->updatePollInterval();
					}
				} else if (resp.status == 404) {
					RestreamView locked;
					locked.locked = true;
					self->restreamView_ = locked;
					self->updateRestreamUi();
					self->updateHeaderBadge();
					self->updatePollInterval();
				}
			},
			Qt::QueuedConnection);
	});

	fetchLiveRecordings();

	if (!isSelfTestArmed() && !layoutPushInFlight_) {
		const int64_t nowMs = monotonicMs();
		if (obs_frontend_streaming_active()) {
			const bool retryDue = lastLayoutPushFailed_ && (nowMs - lastLayoutSentMs_) >= kLayoutRetryMs;
			const bool heartbeatDue = layoutSyncedLive_ &&
						  (nowMs - lastLayoutSentMs_) >= kLayoutHeartbeatMs;
			if (!sentLiveThisStream_ || retryDue || heartbeatDue) {
				updateSceneLayoutUi();
				pushSceneLayout(true, retryDue || heartbeatDue);
			}
		} else if (stopPushPending_ && (nowMs - lastLayoutSentMs_) >= kLayoutRetryMs) {
			pushSceneLayout(false, true);
		}
	}
}

void Dock::fetchLiveRecordings()
{
	if (shuttingDown_ || apiKey_.empty() || authRejected_ || clipping_)
		return;
	const uint64_t gen = generation_;
	const uint64_t seq = ++liveSeq_;
	QPointer<Dock> self(this);
	auto alive = alive_;

	HttpRequest req;
	req.method = "GET";
	req.url = apiBaseUrl() + "/v1/live";
	req.bearerToken = apiKey_;

	httpSend(std::move(req), [self, alive, gen, seq](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, seq, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen ||
				    self->liveSeq_ != seq)
					return;
				if (resp.status == 401 || resp.status == 403) {
					self->handleAuthRejected();
					return;
				}
				if (resp.error.empty() && resp.status == 200) {
					if (auto recs = parseLiveRecordings(resp.body)) {
						self->activeRecording_ = pickActiveRecording(*recs);
						self->updateClipUi();
						return;
					}
				}
				self->activeRecording_.reset();
				self->updateClipUi();
			},
			Qt::QueuedConnection);
	});
}

void Dock::linkRestream()
{
	if (shuttingDown_ || apiKey_.empty() || authRejected_ || !restreamView_ || linkingRestream_)
		return;
	const std::string serverUrl = serverCombo_->currentData().toString().toStdString();
	const QString serverName = serverCombo_->currentText();
	if (!isValidRtmpUrl(serverUrl))
		return;

	const Current current = readCurrent();
	if (current.busy) {
		accountNote_->setText(tr_("Dock.Busy"));
		return;
	}

	if (pendingRestreamLink_.has_value()) {
		auto pending = std::move(*pendingRestreamLink_);
		pendingRestreamLink_.reset();
		const ServiceOutcome out = applyRestreamService(serverUrl, pending.streamKey);
		if (out == ServiceOutcome::Applied) {
			std::fill(pending.streamKey.begin(), pending.streamKey.end(), '\0');
			accountNote_->setText(tr_("Dock.RestreamLinkedNote").arg(serverName));
			refresh();
			return;
		}
		if (out == ServiceOutcome::Busy || out == ServiceOutcome::Failed) {
			pending.serverUrl = serverUrl;
			pending.serverName = serverName;
			pending.persistedOnDisk = writePendingStormClipServiceFile(serverUrl, pending.streamKey);
			pendingRestreamLink_ = std::move(pending);
			accountNote_->setText(out == ServiceOutcome::Busy ? tr_("Dock.Busy")
									  : tr_("Dock.RestreamFailed"));
		} else {
			std::fill(pending.streamKey.begin(), pending.streamKey.end(), '\0');
			accountNote_->setText(tr_("Dock.RestreamFailed"));
		}
		return;
	}

	// Ensure the StormClip profile exists and is active before inspecting its service or rotating the key.
	if (!ensureStormClipProfileActive()) {
		accountNote_->setText(tr_("Dock.RestreamFailed"));
		return;
	}

	// If OBS's StormClip profile already holds the matching Restream key, just switch the edge server URL
	// without rotating the user's ingest key.
	const CurrentService svc = readCurrentService();
	if (matchesRestreamService(svc.type, svc.server, svc.keyId, *restreamView_)) {
		const ServiceOutcome out = applyRestreamService(serverUrl, {});
		if (out == ServiceOutcome::Applied) {
			accountNote_->setText(tr_("Dock.RestreamLinkedNote").arg(serverName));
			refresh();
			return;
		}
		accountNote_->setText(out == ServiceOutcome::Busy ? tr_("Dock.Busy") : tr_("Dock.RestreamFailed"));
		return;
	}

	// Otherwise ask StormClip for an ingest key and configure OBS's StormClip profile in one step.
	linkingRestream_ = true;
	disconnectBtn_->setEnabled(false);
	accountNote_->setText(QString());
	onServerSelectionChanged();

	const std::filesystem::path stormClipDir = findStormClipProfileDir();
	const uint64_t gen = generation_;
	QPointer<Dock> self(this);
	auto alive = alive_;
	HttpRequest req;
	req.method = "POST";
	req.url = apiBaseUrl() + "/v1/restream/key";
	req.bearerToken = apiKey_;

	httpSend(std::move(req), [self, alive, gen, serverUrl, serverName, stormClipDir](HttpResponse resp) {
		if (!alive->load()) {
			if (resp.error.empty() && (resp.status == 201 || resp.status == 200)) {
				if (auto parsed = parseRestreamKeyResult(resp.body))
					writeStormClipServiceFileAt(stormClipDir, serverUrl, parsed->streamKey);
			}
			return;
		}
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, serverUrl, serverName, stormClipDir, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_) {
					if (resp.error.empty() && (resp.status == 201 || resp.status == 200)) {
						if (auto parsed = parseRestreamKeyResult(resp.body))
							writeStormClipServiceFileAt(stormClipDir, serverUrl,
										    parsed->streamKey);
					}
					return;
				}
				if (self->generation_ != gen) {
					if (resp.error.empty() && (resp.status == 201 || resp.status == 200)) {
						if (auto parsed = parseRestreamKeyResult(resp.body)) {
							const ServiceOutcome out =
								applyRestreamService(serverUrl, parsed->streamKey);
							if (out == ServiceOutcome::Busy ||
							    out == ServiceOutcome::Failed) {
								const bool persisted = writePendingStormClipServiceFile(
									serverUrl, parsed->streamKey);
								if (self->pendingRestreamLink_.has_value()) {
									std::fill(self->pendingRestreamLink_->streamKey
											  .begin(),
										  self->pendingRestreamLink_->streamKey
											  .end(),
										  '\0');
								}
								self->pendingRestreamLink_ = PendingRestreamLink{
									serverUrl, parsed->streamKey, serverName,
									persisted};
							}
						}
					}
					return;
				}
				self->linkingRestream_ = false;
				self->disconnectBtn_->setEnabled(true);
				if (!resp.error.empty()) {
					self->accountNote_->setText(
						tr_("Dock.NetworkFailed").arg(QString::fromStdString(resp.error)));
					self->onServerSelectionChanged();
					return;
				}
				if (resp.status == 401 || resp.status == 403) {
					self->handleAuthRejected();
					return;
				}
				if (resp.status == 201 || resp.status == 200) {
					auto parsed = parseRestreamKeyResult(resp.body);
					if (!parsed) {
						self->accountNote_->setText(tr_("Dock.RestreamFailed"));
						self->onServerSelectionChanged();
						return;
					}
					++self->restreamSeq_;
					self->restreamView_ = parsed->view;
					const ServiceOutcome out = applyRestreamService(serverUrl, parsed->streamKey);
					if (out == ServiceOutcome::Applied) {
						if (self->pendingRestreamLink_.has_value()) {
							std::fill(self->pendingRestreamLink_->streamKey.begin(),
								  self->pendingRestreamLink_->streamKey.end(), '\0');
							self->pendingRestreamLink_.reset();
						}
						self->accountNote_->setText(
							tr_("Dock.RestreamLinkedNote").arg(serverName));
					} else if (out == ServiceOutcome::Busy || out == ServiceOutcome::Failed) {
						if (self->pendingRestreamLink_.has_value()) {
							std::fill(self->pendingRestreamLink_->streamKey.begin(),
								  self->pendingRestreamLink_->streamKey.end(), '\0');
						}
						const bool persisted =
							writePendingStormClipServiceFile(serverUrl, parsed->streamKey);
						self->pendingRestreamLink_ = PendingRestreamLink{
							serverUrl, parsed->streamKey, serverName, persisted};
						self->accountNote_->setText(out == ServiceOutcome::Busy
										    ? tr_("Dock.Busy")
										    : tr_("Dock.RestreamFailed"));
					} else {
						self->accountNote_->setText(tr_("Dock.RestreamFailed"));
					}
					self->refresh();
					return;
				}
				const std::string err = parseErrorMessage(resp.body);
				self->accountNote_->setText(err.empty() ? tr_("Dock.RestreamFailed")
									: QString::fromStdString(err));
				self->onServerSelectionChanged();
			},
			Qt::QueuedConnection);
	});
}

void Dock::saveStreamTitle()
{
	if (shuttingDown_ || apiKey_.empty() || authRejected_ || savingTitle_)
		return;
	const std::string title = titleInput_->text().trimmed().toStdString();
	savingTitle_ = true;
	setTitleBtn_->setEnabled(false);

	const uint64_t gen = generation_;
	QPointer<Dock> self(this);
	auto alive = alive_;
	HttpRequest req;
	req.method = "PUT";
	req.url = apiBaseUrl() + "/v1/restream/title";
	req.bearerToken = apiKey_;
	req.body = buildTitleBody(title);

	httpSend(std::move(req), [self, alive, gen, sentTitle = title](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, sentTitle, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen)
					return;
				self->savingTitle_ = false;
				self->setTitleBtn_->setEnabled(true);
				if (!resp.error.empty()) {
					self->accountNote_->setText(
						tr_("Dock.NetworkFailed").arg(QString::fromStdString(resp.error)));
					return;
				}
				if (resp.status == 401 || resp.status == 403) {
					self->handleAuthRejected();
					return;
				}
				if (resp.status == 200) {
					auto view = parseRestreamView(resp.body);
					if (view && view->locked) {
						++self->restreamSeq_;
						self->restreamView_ = std::move(*view);
						self->accountNote_->setText(QString());
						self->updateRestreamUi();
						self->updateHeaderBadge();
					} else if (view && view->hasTitle) {
						if (self->titleInput_->text().trimmed().toStdString() == sentTitle)
							self->titleEdited_ = false;
						++self->restreamSeq_;
						self->restreamView_ = std::move(*view);
						self->accountNote_->setText(QString::fromStdString(
							summarizeTitleSync(*self->restreamView_)));
						self->updateRestreamUi();
					} else {
						self->accountNote_->setText(
							tr_("Dock.NetworkFailed").arg(QStringLiteral("bad response")));
					}
					return;
				}
				const std::string err = parseErrorMessage(resp.body);
				self->accountNote_->setText(
					err.empty() ? tr_("Dock.NetworkFailed").arg(QString("HTTP %1").arg(resp.status))
						    : QString::fromStdString(err));
			},
			Qt::QueuedConnection);
	});
}

void Dock::clipLastMinute()
{
	triggerClip(1);
}

void Dock::triggerClip(int minutes)
{
	if (shuttingDown_ || clipping_)
		return;
	if (apiKey_.empty() || authRejected_) {
		accountNote_->setText(tr_(authRejected_ ? "Dock.DisconnectFailed" : "Dock.ClipSignInFirst"));
		return;
	}

	clipping_ = true;
	clipNote_->setText(tr_("Dock.ClipBusy"));
	updateClipUi();

	const uint64_t gen = generation_;
	QPointer<Dock> self(this);
	auto alive = alive_;

	auto sendClip = [self, alive, gen, minutes](const std::string &recId) {
		if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen)
			return;
		HttpRequest req;
		req.method = "POST";
		const QByteArray encodedId =
			QUrl::toPercentEncoding(QString::fromStdString(recId), {},
						(recId == "." || recId == "..") ? QByteArray(".") : QByteArray());
		req.url = self->apiBaseUrl() + "/v1/live/" + encodedId.toStdString() + "/clip";
		req.bearerToken = self->apiKey_;
		req.body = buildClipBody(minutes);
		httpSend(std::move(req), [self, alive, gen](HttpResponse resp) {
			if (!alive->load())
				return;
			QMetaObject::invokeMethod(
				qApp,
				[self, alive, gen, resp = std::move(resp)]() {
					if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen)
						return;
					self->clipping_ = false;
					if (!resp.error.empty()) {
						self->clipNote_->setText(
							tr_("Dock.NetworkFailed")
								.arg(QString::fromStdString(resp.error)));
					} else if (resp.status == 401 || resp.status == 403) {
						self->handleAuthRejected();
						return;
					} else if (resp.status == 201 || resp.status == 200) {
						auto res = parseClipResult(resp.body);
						obs_log(LOG_INFO, "live clip queued: job=%s",
							res ? res->jobId.c_str() : "unknown");
						self->clipNote_->setText(tr_("Dock.ClipQueued"));
					} else {
						const std::string err = parseErrorMessage(resp.body);
						self->clipNote_->setText(
							err.empty() ? tr_("Dock.NetworkFailed")
									      .arg(QString("HTTP %1").arg(resp.status))
								    : QString::fromStdString(err));
					}
					self->updateClipUi();
				},
				Qt::QueuedConnection);
		});
	};

	if (activeRecording_.has_value()) {
		sendClip(activeRecording_->id);
		return;
	}

	// Fetch live recordings on demand in case the user pressed the hotkey right after going live.
	const uint64_t seq = ++liveSeq_;
	HttpRequest liveReq;
	liveReq.method = "GET";
	liveReq.url = apiBaseUrl() + "/v1/live";
	liveReq.bearerToken = apiKey_;
	httpSend(std::move(liveReq), [self, alive, gen, seq, sendClip](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, gen, seq, sendClip, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->generation_ != gen)
					return;
				if (self->liveSeq_ != seq) {
					self->clipping_ = false;
					self->clipNote_->setText(QString());
					self->updateClipUi();
					return;
				}
				if (resp.status == 401 || resp.status == 403) {
					self->handleAuthRejected();
					return;
				}
				if (!resp.error.empty()) {
					self->clipping_ = false;
					self->clipNote_->setText(
						tr_("Dock.NetworkFailed").arg(QString::fromStdString(resp.error)));
					self->updateClipUi();
					return;
				}
				if (resp.status == 200) {
					if (auto recs = parseLiveRecordings(resp.body)) {
						auto picked = pickActiveRecording(*recs);
						self->activeRecording_ = picked;
						if (picked.has_value()) {
							sendClip(picked->id);
							return;
						}
						self->clipping_ = false;
						self->clipNote_->setText(tr_("Dock.ClipNoRecording"));
						self->updateClipUi();
						return;
					}
				}
				self->clipping_ = false;
				const std::string err = parseErrorMessage(resp.body);
				self->clipNote_->setText(
					err.empty() ? tr_("Dock.NetworkFailed").arg(QString("HTTP %1").arg(resp.status))
						    : QString::fromStdString(err));
				self->updateClipUi();
			},
			Qt::QueuedConnection);
	});
}

void Dock::apply()
{
	if (applying_ || shuttingDown_)
		return;
	applying_ = true;
	button_->setEnabled(false);
	Applied applied;
	{
		ScopeReset reset{applying_};
		applied = applyPreset();
	}
	if (shuttingDown_)
		return;

	pendingRestart_ = applied.outcome == Outcome::AppliedAfterRestart || applied.outcome == Outcome::FailedInPlace;
	switch (applied.outcome) {
	case Outcome::Applied:
		if (applied.previousProfile.empty())
			note_->setText(tr_("Dock.Applied"));
		else if (applied.reusedExisting)
			note_->setText(
				tr_("Dock.AppliedExisting").arg(QString::fromStdString(applied.previousProfile)));
		else
			note_->setText(tr_("Dock.AppliedKept").arg(QString::fromStdString(applied.previousProfile)));
		break;
	case Outcome::AppliedAfterRestart:
		note_->setText(tr_("Dock.Restart"));
		break;
	case Outcome::Busy:
		note_->setText(tr_("Dock.Busy"));
		break;
	case Outcome::NoEncoder:
		note_->setText(tr_("Dock.NoEncoder"));
		break;
	case Outcome::Failed:
		note_->setText(tr_("Dock.Failed"));
		break;
	case Outcome::FailedInPlace:
		note_->setText(tr_("Dock.FailedInPlace"));
		break;
	}
	// Update lastProfile_ before refresh() so switching into StormClip does not clear the note we just set.
	lastProfile_ = readCurrent().profile;
	refresh();
}

void Dock::selfTest()
{
	if (!isSelfTestArmed() || shuttingDown_)
		return;
	const Current before = readCurrent();
	obs_log(LOG_INFO, "selftest before: profile=%s encoder=%s matches=%d busy=%d", before.profile.c_str(),
		before.encoder.id.c_str(), before.matches, before.busy);

	// The lines only move while the dock is shown. This shows it as a window of its own that is never
	// put on the screen, so a test run draws every frame and shows the person at the Mac nothing.
	if (auto *holder = qobject_cast<QDockWidget *>(parentWidget())) {
		holder->setAttribute(Qt::WA_DontShowOnScreen);
		holder->setFloating(true);
		holder->resize(340, 480);
		holder->show();
	}

	const QString folder = qEnvironmentVariable("STORMCLIP_SELFTEST");
	auto *frames = new QTimer(this);
	selfTestTimer_ = frames;
	auto count = std::make_shared<int>(0);
	const auto capture = [this, folder, count]() {
		grab().save(QStringLiteral("%1/frame-%2.png").arg(folder).arg(*count, 2, 10, QLatin1Char('0')));
		obs_log(LOG_INFO, "selftest frame %02d: status=%dpx detail=%dpx note=%dpx", *count, status_->height(),
			detail_->height(), note_->height());
		(*count)++;
	};
	connect(frames, &QTimer::timeout, this, [this, frames, count, capture]() {
		if (shuttingDown_) {
			frames->stop();
			frames->deleteLater();
			return;
		}
		// The first frame is the dock at rest, laid out; the button is pressed right after it.
		capture();
		if (*count == 1)
			button_->click();
		if (*count < 40)
			return;
		frames->stop();
		frames->deleteLater();

		const Current after = readCurrent();
		obs_log(LOG_INFO, "selftest after: profile=%s matches=%d note=%s", after.profile.c_str(), after.matches,
			note_->text().toUtf8().constData());
		// What OBS itself now holds for the stream, not what the files say.
		OBSEncoderAutoRelease live = obs_get_encoder_by_name("advanced_video_stream");
		OBSDataAutoRelease settings = live ? obs_encoder_get_settings(live) : nullptr;
		const char *rc = settings ? obs_data_get_string(settings, "rate_control") : "";
		const char *profile = settings ? obs_data_get_string(settings, "profile") : "";
		const long long bf =
			(settings && obs_data_has_user_value(settings, "bf")) ? obs_data_get_int(settings, "bf") : -1LL;
		long long bframes = -1LL;
		if (settings && obs_data_has_user_value(settings, "bframes")) {
			obs_data_item_t *item = obs_data_item_byname(settings, "bframes");
			if (item) {
				if (obs_data_item_gettype(item) == OBS_DATA_BOOLEAN)
					bframes = obs_data_item_get_bool(item) ? 1LL : 0LL;
				else if (obs_data_item_gettype(item) == OBS_DATA_NUMBER)
					bframes = obs_data_item_get_int(item);
				obs_data_item_release(&item);
			}
		}
		obs_log(LOG_INFO,
			"selftest live encoder: id=%s rate_control=%s bitrate=%lld keyint_sec=%lld profile=%s bf=%lld bframes=%lld",
			live ? obs_encoder_get_id(live) : "none", (rc && *rc) ? rc : "none",
			settings ? obs_data_get_int(settings, "bitrate") : -1LL,
			settings ? obs_data_get_int(settings, "keyint_sec") : -1LL,
			(profile && *profile) ? profile : "none", bf, bframes);
		obs_log(LOG_INFO, "selftest done");
	});
	// Not before the dock has been laid out at its size.
	QTimer::singleShot(200, frames, [this, frames]() {
		if (!shuttingDown_)
			frames->start(16);
	});
}

} // namespace stormclip
