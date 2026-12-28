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
#include "reveal-box.hpp"
#include "secrets.hpp"
#include "setup.hpp"
#include "sign-in.hpp"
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
#include <QScrollBar>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <utility>

namespace stormclip {

namespace {

const char *const kDefaultApiBase = "https://stormclip.live";
const char *const kDashboard = "https://stormclip.live/dashboard";
/** Where a sign-in is approved: the site people are signed in to. Ours to say, so no answer can send a browser elsewhere. */
const char *const kSignInPage = "https://clipswarm.ai/connect";
const char *const kSelfTestSentinel = ".stormclip-selftest";
/** The cards scroll up and down only, so the dock is never narrower than they are: nothing is cut off at the edge. */
class CardScroll : public QScrollArea {
public:
	using QScrollArea::QScrollArea;

	QSize minimumSizeHint() const override
	{
		QSize hint = QScrollArea::minimumSizeHint();
		if (widget())
			hint.setWidth(widget()->minimumSizeHint().width() + verticalScrollBar()->sizeHint().width());
		return hint;
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		if (watched == widget() && event->type() == QEvent::LayoutRequest)
			updateGeometry();
		return QScrollArea::eventFilter(watched, event);
	}
};

/** The gap between two things in a card. */
constexpr int kCardGap = 8;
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
		// Its own error: a folder without a basic.ini says nothing about the folders after it.
		std::error_code entryEc;
		if (!entry.is_directory(entryEc))
			continue;
		const std::filesystem::path iniPath = entry.path() / "basic.ini";
		if (!std::filesystem::is_regular_file(iniPath, entryEc))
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

/** Take a key that was saved for the StormClip profile's next load back out of its service.json. */
void unsavePendingStormClipService(const std::string &streamKey)
{
	char *curNameRaw = obs_frontend_get_current_profile();
	const std::string curName = curNameRaw ? curNameRaw : "";
	bfree(curNameRaw);
	if (curName == kProfileName) {
		// The file goes back to what OBS streams with now.
		obs_frontend_save_streaming_service();
		return;
	}

	const std::filesystem::path dir = findStormClipProfileDir();
	if (dir.empty())
		return;
	const std::string path = (dir / "service.json").u8string();
	OBSDataAutoRelease data = obs_data_create_from_json_file(path.c_str());
	OBSDataAutoRelease settings = data ? obs_data_get_obj(data, "settings") : nullptr;
	if (!settings || streamKey != obs_data_get_string(settings, "key"))
		return;
	obs_data_set_string(settings, "key", "");
	if (!obs_data_save_json_safe(data, path.c_str(), "tmp", "bak"))
		obs_log(LOG_WARNING, "could not take the old account's Restream key out of StormClip service.json");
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

/** Why a key could not be tried or was not taken, in words for the dock. */
/** In the code's place until the server has given one. */
QString noCodeYet()
{
	return QStringLiteral("\u00B7\u00B7\u00B7-\u00B7\u00B7\u00B7");
}

QString connectErrorText(const HttpResponse &resp)
{
	if (!resp.error.empty()) {
		obs_log(LOG_WARNING, "account connect network error: %s", redactSecrets(resp.error).c_str());
		return tr_("Dock.NetworkFailed").arg(QString::fromStdString(resp.error));
	}
	if (resp.status == 401 || resp.status == 403)
		return tr_("Dock.AuthFailed");
	const std::string said = parseErrorMessage(resp.body);
	return said.empty() ? tr_("Dock.NetworkFailed").arg(QString("HTTP %1").arg(resp.status))
			    : QString::fromStdString(said);
}

/** Why the browser sign-in could not go on. There is no key yet, so nothing is said about one. */
QString signInErrorText(const HttpResponse &resp)
{
	if (!resp.error.empty())
		return connectErrorText(resp);
	const std::string said = parseErrorMessage(resp.body);
	if (!said.empty())
		return QString::fromStdString(said);
	return tr_("Dock.NetworkFailed")
		.arg(resp.status == 200 || resp.status == 201 ? QStringLiteral("bad response")
							      : QStringLiteral("HTTP %1").arg(resp.status));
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
	// As tall signed out, without the badge and the refresh button, as with them: the cards below keep their place.
	header->setMinimumHeight(10 + 24 + 8);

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
	auto *scroll = new CardScroll(this);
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
	accountLayout->addLayout(accountHeader);
	// The boxes below bring their own gap, so a closed one leaves none behind.
	accountLayout->setSpacing(0);

	// Which account this is, and the two ways out of it
	accountBox_ = new RevealBox(kCardGap, accountCard);
	auto *accountRow = new QHBoxLayout();
	accountRow->setSpacing(6);
	accountName_ = new SwapLabel(accountBox_->content());
	accountName_->setObjectName(QStringLiteral("scAccountName"));
	accountName_->setSingleLine(true);
	switchBtn_ = new QPushButton(tr_("Dock.SwitchAccount"), accountBox_->content());
	switchBtn_->setObjectName(QStringLiteral("scLinkBtn"));
	logOutBtn_ = new QPushButton(tr_("Dock.LogOut"), accountBox_->content());
	logOutBtn_->setObjectName(QStringLiteral("scLinkBtn"));
	logOutBtn_->setProperty("danger", true);
	accountRow->addWidget(accountName_, 1);
	accountRow->addWidget(switchBtn_);
	accountRow->addWidget(logOutBtn_);
	accountBox_->contentLayout()->addLayout(accountRow);
	accountLayout->addWidget(accountBox_);

	// Signed out, or switching to another account
	connectBox_ = new RevealBox(kCardGap, accountCard);
	QWidget *connectPane = connectBox_->content();
	auto *connectLayout = connectBox_->contentLayout();
	connectLayout->setSpacing(0);

	connectHint_ = new SwapLabel(connectPane);
	connectHint_->setSecondary(true);
	connectHint_->setText(tr_("Dock.ConnectHint"));
	connectLayout->addWidget(connectHint_);

	const auto makeButton = [](const char *text, const char *look, QWidget *parent) {
		auto *made = new QPushButton(tr_(text), parent);
		made->setObjectName(QString::fromUtf8(look));
		return made;
	};
	const auto makeRow = [](std::initializer_list<QWidget *> parts) {
		auto *row = new QHBoxLayout();
		row->setSpacing(6);
		for (QWidget *part : parts)
			row->addWidget(part, row->count() == 0 ? 1 : 0);
		return row;
	};
	const auto makeLink = [&](const char *text, QWidget *parent) {
		auto *made = makeButton(text, "scLinkBtn", parent);
		made->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
		return made;
	};

	browserBox_ = new RevealBox(8, connectPane);
	QWidget *browserPane = browserBox_->content();
	browserBox_->contentLayout()->setSpacing(6);
	signInBtn_ = makeButton("Dock.SignIn", "scPrimaryBtn", browserPane);
	cancelSwitchBtn_ = makeButton("Dock.CancelSwitch", "scSecondaryBtn", browserPane);
	cancelSwitchBtn_->setVisible(false);
	auto *useKeyBtn = makeLink("Dock.UseKey", browserPane);
	browserBox_->contentLayout()->addLayout(makeRow({signInBtn_, cancelSwitchBtn_}));
	browserBox_->contentLayout()->addWidget(useKeyBtn, 0, Qt::AlignHCenter);
	connectLayout->addWidget(browserBox_);

	codeBox_ = new RevealBox(8, connectPane);
	QWidget *codePane = codeBox_->content();
	codeBox_->contentLayout()->setSpacing(6);
	codeLabel_ = new SwapLabel(codePane);
	codeLabel_->setObjectName(QStringLiteral("scCode"));
	codeLabel_->setSingleLine(true);
	codeLabel_->setText(noCodeYet());
	elsewhereLabel_ = new SwapLabel(codePane);
	elsewhereLabel_->setSecondary(true);
	openAgainBtn_ = makeButton("Dock.OpenAgain", "scSecondaryBtn", codePane);
	cancelSignInBtn_ = makeButton("Dock.CancelSwitch", "scSecondaryBtn", codePane);
	codeBox_->contentLayout()->addWidget(codeLabel_);
	codeBox_->contentLayout()->addWidget(elsewhereLabel_);
	codeBox_->contentLayout()->addLayout(makeRow({openAgainBtn_, cancelSignInBtn_}));
	auto *keyNotCodeBtn = makeLink("Dock.UseKey", codePane);
	codeBox_->contentLayout()->addWidget(keyNotCodeBtn, 0, Qt::AlignHCenter);
	connectLayout->addWidget(codeBox_);

	keyBox_ = new RevealBox(8, connectPane);
	QWidget *keyPane = keyBox_->content();
	keyBox_->contentLayout()->setSpacing(6);
	apiKeyInput_ = new QLineEdit(keyPane);
	apiKeyInput_->setObjectName(QStringLiteral("scInput"));
	apiKeyInput_->setEchoMode(QLineEdit::Password);
	apiKeyInput_->setPlaceholderText(tr_("Dock.ApiKeyPlaceholder"));
	connectBtn_ = makeButton("Dock.Connect", "scPrimaryBtn", keyPane);
	auto *getKeyBtn = makeButton("Dock.GetKey", "scSecondaryBtn", keyPane);
	cancelKeySwitchBtn_ = makeButton("Dock.CancelSwitch", "scSecondaryBtn", keyPane);
	cancelKeySwitchBtn_->setVisible(false);
	auto *useBrowserBtn = makeLink("Dock.UseBrowser", keyPane);
	keyBox_->contentLayout()->addLayout(makeRow({apiKeyInput_, cancelKeySwitchBtn_}));
	keyBox_->contentLayout()->addLayout(makeRow({connectBtn_, getKeyBtn}));
	keyBox_->contentLayout()->addWidget(useBrowserBtn, 0, Qt::AlignHCenter);
	connectLayout->addWidget(keyBox_);
	accountLayout->addWidget(connectBox_);

	// Signed in: Restream
	connectedBox_ = new RevealBox(kCardGap, accountCard);
	QWidget *connectedPane = connectedBox_->content();
	auto *connectedLayout = connectedBox_->contentLayout();
	connectedLayout->setSpacing(0);

	restreamStatus_ = new SwapLabel(connectedPane);
	connectedLayout->addWidget(restreamStatus_);

	// What an account with Restream has under that line; it opens once the server has answered.
	restreamBox_ = new RevealBox(kCardGap, connectedPane);
	QWidget *restreamPane = restreamBox_->content();
	auto *restreamLayout = restreamBox_->contentLayout();
	restreamLayout->setSpacing(8);

	targetsRow_ = new QWidget(restreamPane);
	targetsLayout_ = new QHBoxLayout(targetsRow_);
	targetsLayout_->setContentsMargins(0, 0, 0, 0);
	targetsLayout_->setSpacing(6);
	targetsRow_->setVisible(false);
	restreamLayout->addWidget(targetsRow_);

	restreamControls_ = new QWidget(restreamPane);
	auto *rcLayout = new QVBoxLayout(restreamControls_);
	rcLayout->setContentsMargins(0, 0, 0, 0);
	rcLayout->setSpacing(0);

	serverCombo_ = new QComboBox(restreamControls_);
	serverCombo_->setObjectName(QStringLiteral("scCombo"));
	linkedBox_ = new RevealBox(6, restreamControls_);
	linkedLabel_ = new QLabel(linkedBox_->content());
	linkedLabel_->setObjectName(QStringLiteral("scLinked"));
	linkedLabel_->setWordWrap(true);
	linkedBox_->contentLayout()->addWidget(linkedLabel_);
	linkBox_ = new RevealBox(6, restreamControls_);
	linkRestreamBtn_ = new QPushButton(tr_("Dock.RestreamLink"), linkBox_->content());
	linkBox_->contentLayout()->addWidget(linkRestreamBtn_);
	linkRestreamBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));

	routeNote_ = new SwapLabel(restreamControls_);

	rcLayout->addWidget(serverCombo_);
	rcLayout->addSpacing(6);
	rcLayout->addWidget(routeNote_);
	rcLayout->addWidget(linkedBox_);
	rcLayout->addWidget(linkBox_);
	restreamLayout->addWidget(restreamControls_);

	auto *titleRow = new QWidget(restreamPane);
	auto *titleLayout = new QHBoxLayout(titleRow);
	titleLayout->setContentsMargins(0, 0, 0, 0);
	titleLayout->setSpacing(6);
	titleInput_ = new QLineEdit(titleRow);
	titleInput_->setObjectName(QStringLiteral("scInput"));
	titleInput_->setPlaceholderText(tr_("Dock.TitlePlaceholder"));
	setTitleBtn_ = new QPushButton(tr_("Dock.SetTitle"), titleRow);
	setTitleBtn_->setObjectName(QStringLiteral("scSecondaryBtn"));
	titleLayout->addWidget(titleInput_, 1);
	titleLayout->addWidget(setTitleBtn_);
	restreamLayout->addWidget(titleRow);
	connectedLayout->addWidget(restreamBox_);

	accountLayout->addWidget(connectedBox_);

	accountLayout->addSpacing(kCardGap);
	accountNote_ = new SwapLabel(accountCard);
	accountNote_->setSecondary(true);
	accountLayout->addWidget(accountNote_);
	auto *accountSection = new QVBoxLayout();
	accountSection->setSpacing(0);
	accountSection->addWidget(accountCard);

	// Card 3: Live Clip (open when connected)
	QVBoxLayout *clipLayout = nullptr;
	clipBox_ = new RevealBox(body->spacing(), content);
	auto *clipCard = makeCard(clipBox_->content(), &clipLayout);
	clipBox_->contentLayout()->addWidget(clipCard);
	accountSection->addWidget(clipBox_);

	auto *clipHeader = new QHBoxLayout();
	clipHeader->setSpacing(4);
	clipHeader->addWidget(makeSectionHeader(tr_("Dock.SectionClip"), clipCard));
	clipHeader->addStretch(1);

	auto makeDurBtn = [&](const QString &label, int minutes) {
		auto *b = new QPushButton(label, clipCard);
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

	clipBtn_ = new QPushButton(tr_("Dock.ClipNow").arg(1), clipCard);
	clipBtn_->setObjectName(QStringLiteral("scClipBtn"));
	clipNote_ = new SwapLabel(clipCard);
	clipNote_->setSecondary(true);
	auto *hotkeyHint = new QLabel(tr_("Dock.HotkeyHint"), clipCard);
	hotkeyHint->setObjectName(QStringLiteral("scHint"));
	hotkeyHint->setWordWrap(true);

	clipLayout->addWidget(clipBtn_);
	clipLayout->addWidget(clipNote_);
	clipLayout->addWidget(hotkeyHint);
	body->addLayout(accountSection);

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
	connect(switchBtn_, &QPushButton::clicked, this, &Dock::startSwitch);
	connect(signInBtn_, &QPushButton::clicked, this, &Dock::signInWithBrowser);
	connect(openAgainBtn_, &QPushButton::clicked, this, &Dock::openSignInPage);
	connect(cancelSignInBtn_, &QPushButton::clicked, this, &Dock::cancelSignIn);
	connect(useKeyBtn, &QPushButton::clicked, this, &Dock::useApiKey);
	connect(keyNotCodeBtn, &QPushButton::clicked, this, &Dock::useApiKey);
	connect(useBrowserBtn, &QPushButton::clicked, this, &Dock::useBrowser);
	connect(cancelSwitchBtn_, &QPushButton::clicked, this, &Dock::cancelSwitch);
	connect(cancelKeySwitchBtn_, &QPushButton::clicked, this, &Dock::cancelSwitch);
	connect(logOutBtn_, &QPushButton::clicked, this, &Dock::logOut);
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

	signIn_ = new SignIn(this);
	signIn_->onCode = [this]() {
		updateAccountUi();
		openSignInPage();
	};
	signIn_->onApproved = [this](const std::string &key) {
		checkKey(key);
	};
	signIn_->onFailed = [this](SignIn::Failure failure, const HttpResponse &said) {
		if (failure == SignIn::Failure::Unsupported)
			useKey_ = true;
		connectFailed(failure == SignIn::Failure::Denied        ? tr_("Dock.SignInDenied")
			      : failure == SignIn::Failure::Expired     ? tr_("Dock.SignInExpired")
			      : failure == SignIn::Failure::Unsupported ? tr_("Dock.SignInUnsupported")
									: signInErrorText(said));
	};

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
	color: #e5e9f0;
}
#stormclipDock #scLinkBtn[danger="true"]:hover {
	color: #f87171;
}
#stormclipDock #scLinkBtn:disabled {
	color: rgba(180, 188, 200, 0.38);
}
#stormclipDock #scCode QLabel {
	font-size: 22px;
	font-weight: 700;
	letter-spacing: 2px;
}
#stormclipDock #scAccountName QLabel {
	font-size: 13px;
	font-weight: 600;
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
	streamingStarting_ = false;
	cleanScreenTrack_.detach();
	cleanVideoTrack_.detach();
	alive_->store(false);
	signIn_->shutDown();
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
	if (signInBtn_)
		signInBtn_->setEnabled(false);
	if (openAgainBtn_)
		openAgainBtn_->setEnabled(false);
	if (switchBtn_)
		switchBtn_->setEnabled(false);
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
	if (shouldDetachStaleCleanVideoTrack(cleanVideoTrack_.attached(), streamingStarting_,
					     obs_frontend_streaming_active(), cleanVideoTrack_.outputActive()))
		detachCleanVideoTrack();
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
	if (!roleOverridesLoaded_) {
		roleOverrides_ = loadSceneRoleOverrides();
		roleOverridesLoaded_ = true;
	}
	cleanVideoEnabled_ = loadCleanVideoEnabled();
	currentLayout_ = readCurrentSceneLayout(roleOverrides_);
	const Current current = readCurrent();
	const CurrentService svc = readCurrentService();
	const bool onStormClip = current.profile == kProfileName;
	const std::string camSource = pickCleanFacecamSourceName(currentLayout_);
	OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
	const CleanVideoBitratePlan plan =
		streamVideoBitratePlan(cleanVideoEnabled_, onStormClip, svc.keyId, camSource);

	if (plan.facecamKbps > 0) {
		if (cleanVideoTrack_.attachToStreamingOutput(out, camSource, current.encoder)) {
			if (shouldAttachCleanScreen(loadCleanScreenEnabled(), cleanVideoTrack_.attached(), svc.keyId,
						    svc.server) &&
			    !cleanScreenTrack_.attachToStreamingOutput(out, kCleanScreenScene, current.encoder,
								       camSource))
				obs_log(LOG_WARNING, "clean screen unavailable, keeping program and facecam");
			streamingStarting_ = true;
			const uint64_t startSeq = ++streamStartSeq_;
			if (CleanVideoTrackController::applyMainEncoderBitrate(out, plan.mainKbps))
				mainBitrateAdjusted_ = true;
			// Runs on the next UI tick after OBSBasic::StartStreaming() calls obs_output_start().
			// If start succeeded, libobs already emitted "starting" or activated the output synchronously
			// (and will emit STREAMING_STARTED or STREAMING_STOPPED later). If neither happened,
			// StartStreaming() failed synchronously without STREAMING_STOPPED, so detach right away.
			auto alive = alive_;
			QMetaObject::invokeMethod(
				this,
				[this, alive, startSeq]() {
					if (!alive->load() || shuttingDown_ || startSeq != streamStartSeq_)
						return;
					if (streamingStarting_ && !cleanVideoTrack_.outputStartConfirmed() &&
					    !obs_frontend_streaming_active()) {
						detachCleanVideoTrack();
						updateCleanVideoUi();
					}
				},
				Qt::QueuedConnection);
			return;
		}
	}

	streamingStarting_ = false;
	++streamStartSeq_;
	cleanScreenTrack_.detach();
	cleanVideoTrack_.detach();
	if (onStormClip && (cleanVideoEnabled_ || mainBitrateAdjusted_)) {
		if (CleanVideoTrackController::applyMainEncoderBitrate(out, kTotalVideoBudgetKbps))
			mainBitrateAdjusted_ = false;
		if (cleanVideoEnabled_) {
			if (svc.keyId.empty()) {
				obs_log(LOG_INFO,
					"clean facecam layer skipped: non-Restream service (keeping %d kbps on main track)",
					kTotalVideoBudgetKbps);
			} else if (camSource.empty()) {
				obs_log(LOG_INFO,
					"clean facecam layer skipped: active scene '%s' has no visible facecam "
					"(keeping %d kbps on main track)",
					currentLayout_.scene.c_str(), kTotalVideoBudgetKbps);
			}
		}
	}
}

void Dock::onStreamingStarted()
{
	streamingStarting_ = false;
}

void Dock::detachCleanVideoTrack()
{
	streamingStarting_ = false;
	cleanScreenTrack_.detach();
	cleanVideoTrack_.detach();
	if (mainBitrateAdjusted_ && !shuttingDown_ && readCurrent().profile == kProfileName) {
		OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
		if (CleanVideoTrackController::applyMainEncoderBitrate(out, kTotalVideoBudgetKbps))
			mainBitrateAdjusted_ = false;
	}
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

	if (cleanVideoTrack_.attached() && (streamingStarting_ || obs_frontend_streaming_active())) {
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

	const std::string camSource = pickCleanFacecamSourceName(currentLayout_);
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

	auto report = currentLayout_;
	report.cleanScreen = cleanScreenTrack_.attached() && cleanVideoTrack_.attached();
	const std::string sig = layoutSignature(report, streaming, keyId);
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
	req.body = buildLayoutBody(report, streaming, keyId);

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
	roleOverridesLoaded_ = true;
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
	const bool connected = !apiKey_.empty();
	const bool signedIn = connected && !authRejected_;
	refreshBtn_->setVisible(signedIn);
	connectBtn_->setEnabled(!connecting_);
	apiKeyInput_->setEnabled(!connecting_);
	updateAccountName();
	updateRestreamUi();
	updateClipUi();

	// What a box holds is settled before the box opens on it.
	const bool askForKey = !connected || switching_;
	const bool waiting = signIn_->running();
	if ((askForKey && !connectBox_->isOpen()) || (!switching_ && !connected)) {
		cancelSwitchBtn_->setVisible(switching_);
		cancelKeySwitchBtn_->setVisible(switching_);
	}
	if (askForKey) {
		const QString name = accountName();
		if (switching_ && name.isEmpty())
			connectHint_->setText(waiting ? tr_("Dock.SwitchCodeHintNoName")
						      : tr_("Dock.SwitchHintNoName"));
		else if (switching_)
			connectHint_->setText(
				(waiting ? tr_("Dock.SwitchCodeHint") : tr_("Dock.SwitchHint")).arg(name));
		else
			connectHint_->setText(waiting ? tr_("Dock.SignInHint") : tr_("Dock.ConnectHint"));
		if (waiting) {
			codeLabel_->setText(signIn_->code().isEmpty() ? noCodeYet() : signIn_->code());
			// Held together, so the address never breaks at its slash.
			const QString address = QString::fromStdString(signInPage()).section(QStringLiteral("//"), 1);
			elsewhereLabel_->setText(
				tr_("Dock.SignInElsewhere")
					.arg(QString(address).replace(QLatin1Char('/'), QStringLiteral("/\u2060"))));
		}
		openAgainBtn_->setEnabled(waiting && !signIn_->code().isEmpty() && !connecting_);
		browserBox_->setOpen(!waiting && !useKey_);
		codeBox_->setOpen(waiting);
		keyBox_->setOpen(!waiting && useKey_);
	}
	accountBox_->setOpen(!askForKey);
	connectBox_->setOpen(askForKey);
	connectedBox_->setOpen(!askForKey);
	clipBox_->setOpen(signedIn);
	updateSwitchButtons();
	updatePollInterval();
}

/** The account's name, or nothing when the server has none to show. */
QString Dock::accountName() const
{
	return restreamView_ ? QString::fromStdString(restreamView_->accountName) : QString();
}

void Dock::updateAccountName()
{
	if (apiKey_.empty())
		return;
	const QString name = accountName().isEmpty() ? tr_("Dock.ThisAccount") : accountName();
	accountName_->setText(name);
	accountName_->setToolTip(name);
}

void Dock::updateSwitchButtons()
{
	// Mid-stream OBS goes on sending to the account it started on, while the title and the clips here would go to
	// the new one. So the account only changes between streams.
	const bool streaming = !shuttingDown_ && obs_frontend_streaming_active();
	switchBtn_->setEnabled(!linkingRestream_ && !streaming);
	switchBtn_->setToolTip(streaming ? tr_("Dock.SwitchWhileLive") : QString());
	logOutBtn_->setEnabled(!linkingRestream_);
}

void Dock::updateRestreamUi()
{
	if (apiKey_.empty())
		return;
	updateAccountName();
	updateSwitchButtons();

	if (authRejected_) {
		restreamStatus_->setText(tr_("Dock.AuthFailed"));
		restreamBox_->setOpen(false);
		return;
	}

	if (!restreamView_) {
		restreamStatus_->setText(tr_("Dock.Connecting"));
		restreamBox_->setOpen(false);
		return;
	}

	const RestreamView &view = *restreamView_;
	if (view.locked) {
		restreamStatus_->setText(tr_("Dock.RestreamLocked"));
		restreamBox_->setOpen(false);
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

	if (!titleEdited_ && !titleInput_->hasFocus()) {
		titleInput_->setText(QString::fromStdString(view.title));
	}
	setTitleBtn_->setEnabled(!savingTitle_);
	restreamBox_->setOpen(true);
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

	switch (streamRoute(svc.keyId, svc.hasKey, view)) {
	case StreamRoute::OtherKey:
		routeNote_->setText(accountName().isEmpty() ? tr_("Dock.RouteOtherKeyNoName")
							    : tr_("Dock.RouteOtherKey").arg(accountName()));
		break;
	case StreamRoute::Elsewhere:
		routeNote_->setText(tr_("Dock.RouteElsewhere"));
		break;
	default:
		routeNote_->setText(QString());
		break;
	}

	if (exactServer) {
		const std::string serverName = matchingServerName(svc.server, view);
		linkedLabel_->setText(tr_("Dock.RestreamLinked").arg(QString::fromStdString(serverName)));
	} else {
		linkRestreamBtn_->setEnabled(!linkingRestream_ && !current.busy);
		if (linkingRestream_)
			linkRestreamBtn_->setText(tr_("Dock.RestreamLinking"));
		else if (keyMatches)
			linkRestreamBtn_->setText(tr_("Dock.RestreamSwitch").arg(selectedName));
		else
			linkRestreamBtn_->setText(tr_("Dock.RestreamLink"));
	}
	linkedBox_->setOpen(exactServer);
	linkBox_->setOpen(!exactServer);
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

void Dock::startSwitch()
{
	if (shuttingDown_ || switching_ || connecting_ || linkingRestream_ || apiKey_.empty() || isSelfTestArmed())
		return;
	if (obs_frontend_streaming_active()) {
		accountNote_->setText(tr_("Dock.SwitchWhileLive"));
		return;
	}
	switching_ = true;
	useKey_ = false;
	signInWithBrowser();
}

void Dock::signInWithBrowser()
{
	if (shuttingDown_ || connecting_ || signIn_->running() || isSelfTestArmed())
		return;
	useKey_ = false;
	accountNote_->setText(QString());
	signIn_->start(apiBaseUrl());
	updateAccountUi();
}

/** The page that approves. It takes the code typed by hand too, so any other device will do. */
std::string Dock::signInPage() const
{
	return qEnvironmentVariableIsEmpty("STORMCLIP_API_BASE") ? std::string(kSignInPage) : apiBaseUrl() + "/connect";
}

void Dock::openSignInPage()
{
	if (shuttingDown_ || signIn_->code().isEmpty() || isSelfTestArmed())
		return;
	QDesktopServices::openUrl(
		QUrl(QString::fromStdString(signInPage()) + QStringLiteral("?code=") + signIn_->code()));
}

void Dock::cancelSignIn()
{
	if (switching_) {
		cancelSwitch();
		return;
	}
	++connectSeq_;
	connecting_ = false;
	signIn_->stop();
	accountNote_->setText(QString());
	updateAccountUi();
}

void Dock::useApiKey()
{
	if (connecting_)
		return;
	signIn_->stop();
	useKey_ = true;
	accountNote_->setText(QString());
	updateAccountUi();
	apiKeyInput_->setFocus();
}

void Dock::useBrowser()
{
	if (connecting_)
		return;
	useKey_ = false;
	apiKeyInput_->clear();
	accountNote_->setText(QString());
	updateAccountUi();
}

void Dock::cancelSwitch()
{
	if (shuttingDown_ || !switching_)
		return;
	// An answer still on its way is for a key the person no longer wants.
	++connectSeq_;
	switching_ = false;
	connecting_ = false;
	useKey_ = false;
	signIn_->stop();
	apiKeyInput_->clear();
	accountNote_->setText(QString());
	updateAccountUi();
}

void Dock::connectFailed(const QString &message)
{
	connecting_ = false;
	// A key the browser approved and the dock cannot use is taken back.
	signIn_->stop();
	accountNote_->setText(message);
	updateAccountUi();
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
	checkKey(key);
}

/** Whose key is it, and what is the account's Restream? Only an answer to that makes the dock that account. */
void Dock::checkKey(const std::string &key)
{
	connecting_ = true;
	accountNote_->setText(tr_("Dock.Connecting"));
	updateAccountUi();

	// Counted apart from generation_: while another key is tried, the account in use goes on as it was.
	const uint64_t attempt = ++connectSeq_;
	QPointer<Dock> self(this);
	auto alive = alive_;
	HttpRequest req;
	req.method = "GET";
	req.url = apiBaseUrl() + "/v1/restream";
	req.bearerToken = key;

	httpSend(std::move(req), [self, alive, attempt, key](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, attempt, key, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->connectSeq_ != attempt)
					return;
				if (resp.error.empty() && resp.status == 200) {
					if (auto view = parseRestreamView(resp.body))
						self->finishConnect(key, std::move(*view));
					else
						self->connectFailed(
							tr_("Dock.NetworkFailed").arg(QStringLiteral("bad response")));
					return;
				}
				// 404: Restream is not for this account, or the key is no account's. /v1/live tells which.
				if (resp.error.empty() && resp.status == 404) {
					self->connectWithoutRestream(key, attempt);
					return;
				}
				self->connectFailed(connectErrorText(resp));
			},
			Qt::QueuedConnection);
	});
}

void Dock::connectWithoutRestream(const std::string &key, uint64_t attempt)
{
	QPointer<Dock> self(this);
	auto alive = alive_;
	HttpRequest req;
	req.method = "GET";
	req.url = apiBaseUrl() + "/v1/live";
	req.bearerToken = key;

	httpSend(std::move(req), [self, alive, attempt, key](HttpResponse resp) {
		if (!alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, attempt, key, resp = std::move(resp)]() {
				if (!self || !alive->load() || self->shuttingDown_ || self->connectSeq_ != attempt)
					return;
				if (!resp.error.empty() || resp.status != 200) {
					self->connectFailed(connectErrorText(resp));
					return;
				}
				RestreamView locked;
				locked.locked = true;
				self->finishConnect(key, std::move(locked));
			},
			Qt::QueuedConnection);
	});
}

/** The key is an account's: from here on the dock is that account. */
void Dock::finishConnect(const std::string &key, RestreamView view)
{
	const bool switched = switching_;
	// The stream began while the key was being checked.
	if (switched && obs_frontend_streaming_active()) {
		connectFailed(tr_("Dock.SwitchWhileLive"));
		return;
	}
	if (!saveApiKey(key)) {
		connectFailed(tr_("Dock.KeychainFailed"));
		return;
	}
	// Another account's stream key, still waiting to go into OBS, must not arrive there later: not from here, and
	// not from the profile's file when OBS next loads it.
	if (pendingRestreamLink_.has_value() && extractRestreamKeyId(pendingRestreamLink_->streamKey) != view.keyId) {
		if (pendingRestreamLink_->persistedOnDisk)
			unsavePendingStormClipService(pendingRestreamLink_->streamKey);
		std::fill(pendingRestreamLink_->streamKey.begin(), pendingRestreamLink_->streamKey.end(), '\0');
		pendingRestreamLink_.reset();
	}
	signIn_->finish();
	if (switched) {
		if (apiKey_ != key)
			revokeOwnKey(apiKey_);
		forgetSession();
	}
	connecting_ = false;
	switching_ = false;
	useKey_ = false;
	++restreamSeq_;
	++liveSeq_;
	apiKey_ = key;
	apiKeyInput_->clear();
	restreamView_ = std::move(view);
	// An account without Restream has no button here that changes where OBS streams, so it is said once.
	const bool strandedKey = switched && restreamView_->locked && !readCurrentService().keyId.empty();
	accountNote_->setText(strandedKey ? tr_("Dock.RouteLeftBehind") : QString());
	updateAccountUi();
	updateSceneLayoutSyncNote();
	updateHeaderBadge();
	fetchLiveRecordings();

	if (stopPushPending_ &&
	    !matchesAccountIdentity(pendingStopRestreamKeyId_, pendingStopKeyPrefix_, apiKey_, restreamView_)) {
		// Never replay a previous account's pending stop onto a different account.
		clearPendingStop();
		updateSceneLayoutSyncNote();
	}
	if (obs_frontend_streaming_active())
		pushSceneLayout(true, true);
	else if (stopPushPending_)
		pushSceneLayout(false, true);
}

/** Nobody uses this key again. The server revokes one that a sign-in made, and leaves one the person made alone. */
void Dock::revokeOwnKey(const std::string &key)
{
	if (key.empty())
		return;
	HttpRequest req;
	req.method = "DELETE";
	req.url = apiBaseUrl() + "/v1/device/key";
	req.bearerToken = key;
	httpSend(std::move(req), [](HttpResponse resp) {
		if (!resp.error.empty() || (resp.status != 200 && resp.status != 401 && resp.status != 404))
			obs_log(LOG_WARNING, "could not revoke the key this computer used (HTTP %d)", resp.status);
	});
}

/** Drop everything that belongs to the account in use. What the dock shows is the caller's to update. */
void Dock::forgetSession()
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
	restreamView_.reset();
	activeRecording_.reset();
	titleEdited_ = false;
	linkingRestream_ = false;
	savingTitle_ = false;
	clipping_ = false;
	authRejected_ = false;
	clipNote_->setText(QString());
}

void Dock::resetAccountSession(const QString &accountMessage)
{
	forgetSession();
	if (pendingRestreamLink_.has_value()) {
		const bool saved = pendingRestreamLink_->persistedOnDisk ||
				   writePendingStormClipServiceFile(pendingRestreamLink_->serverUrl,
								    pendingRestreamLink_->streamKey);
		if (saved) {
			std::fill(pendingRestreamLink_->streamKey.begin(), pendingRestreamLink_->streamKey.end(), '\0');
			pendingRestreamLink_.reset();
		}
	}
	++connectSeq_;
	connecting_ = false;
	switching_ = false;
	useKey_ = false;
	signIn_->stop();
	accountNote_->setText(accountMessage);
	updateAccountUi();
	updateSceneLayoutSyncNote();
	updateHeaderBadge();
}

void Dock::handleAuthRejected()
{
	if (clearApiKey()) {
		resetAccountSession(tr_("Dock.SignedOut"));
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
	++connectSeq_;
	connecting_ = false;
	switching_ = false;
	useKey_ = false;
	signIn_->stop();
	linkingRestream_ = false;
	savingTitle_ = false;
	clipping_ = false;
	accountNote_->setText(tr_("Dock.DisconnectFailed"));
	clipNote_->setText(QString());
	updateAccountUi();
	updateSceneLayoutSyncNote();
	updateHeaderBadge();
}

void Dock::logOut()
{
	if (shuttingDown_ || linkingRestream_)
		return;
	if (!clearApiKey()) {
		accountNote_->setText(tr_("Dock.DisconnectFailed"));
		return;
	}
	revokeOwnKey(apiKey_);
	resetAccountSession(QString());
}

/** A newer view of the account in use. Only the card's own read says the name, so the others keep the last one. */
void Dock::takeView(RestreamView view)
{
	if (view.accountName.empty() && restreamView_)
		view.accountName = restreamView_->accountName;
	restreamView_ = std::move(view);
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
						self->takeView(std::move(*view));
						self->updateRestreamUi();
						self->updateHeaderBadge();
						self->updatePollInterval();
					}
				} else if (resp.status == 404) {
					RestreamView locked;
					locked.locked = true;
					self->takeView(std::move(locked));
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
	updateSwitchButtons();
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
				self->updateSwitchButtons();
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
					self->takeView(std::move(parsed->view));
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
						self->takeView(std::move(*view));
						self->accountNote_->setText(QString());
						self->updateRestreamUi();
						self->updateHeaderBadge();
					} else if (view && view->hasTitle) {
						if (self->titleInput_->text().trimmed().toStdString() == sentTitle)
							self->titleEdited_ = false;
						++self->restreamSeq_;
						self->takeView(std::move(*view));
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
