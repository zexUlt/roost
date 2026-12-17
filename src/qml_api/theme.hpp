#pragma once

#include <QtQml/qqmlregistration.h>
#include <QColor>
#include <QFont>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include "core/terminal_theme.hpp"
#include "core/theme_source.hpp"

namespace roost {

// Roost.theme: the colours of the window and of the panels, by role (design.md
// §5). A role is what a colour is for, not where it is drawn: a QML file takes
// `Roost.theme.textSecondary`, never a literal, and a gate keeps it so
// (tools/check_qml_colors.sh). Built-in plugins read it through the public API
// like any other (ADR 009).
//
// The tokens are read-only to QML. The default theme is the resource
// themes/default.json of the core library; load() puts a theme over the
// current one, and follow() takes the theme that a settings document names
// (both C++ only). The terminal tokens (terminalForeground, ...) are not
// properties: the terminals take them as terminalColors().
//
// The fonts are tokens too, but they come from the settings and not from a
// theme: terminalFont (the terminals' font) and uiFont (the font of the
// window), both `font` values. follow() reads settings.terminalFont
// {family, size}, settings.uiFont {family} and settings.uiFontSize; what they
// leave out is the system
// monospace font at its size of today and the application's default font. The
// type scale (titleFont, ... smallFont) is uiFont at a ratio of its size.
//
// The `focus` token is the one colour that a setting may change: follow() takes
// settings.focusColor {preset, custom} over the theme's own `focus`. A custom
// colour is applied as it is; if it is below the contrast that design.md §18
// asks of `focus` on `surface`, `canvas`, `cursorFocused` or
// `selectedBackground` (the worst pair of the current theme), settingsProblems
// has a line saying so. Only a key that is not a colour is refused, with a line
// too: the token is the theme's own.
class Theme : public QObject {
    Q_OBJECT
    QML_ANONYMOUS

    // The window behind the panels.
    Q_PROPERTY(QColor windowBackground READ windowBackground NOTIFY changed)
    // What Qt Quick Controls draw on the window: the text (also of buttons and
    // fields), the background of a button, the background of a text field.
    // They become the `palette` of the window (Main.qml).
    Q_PROPERTY(QColor windowText READ windowText NOTIFY changed)
    Q_PROPERTY(QColor controlBackground READ controlBackground NOTIFY changed)
    Q_PROPERTY(QColor inputBackground READ inputBackground NOTIFY changed)
    // The background of a panel, and of what lies over one.
    Q_PROPERTY(QColor panelBackground READ panelBackground NOTIFY changed)
    Q_PROPERTY(QColor overlayBackground READ overlayBackground NOTIFY changed)
    // Text on a panel: normal, emphasised, secondary, muted.
    Q_PROPERTY(QColor text READ text NOTIFY changed)
    Q_PROPERTY(QColor textStrong READ textStrong NOTIFY changed)
    Q_PROPERTY(QColor textSecondary READ textSecondary NOTIFY changed)
    Q_PROPERTY(QColor textMuted READ textMuted NOTIFY changed)
    // The accent, and its tint over a row; the selection of text.
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor accentTint READ accentTint NOTIFY changed)
    Q_PROPERTY(QColor selection READ selection NOTIFY changed)
    // The cursor of a list, with and without the keyboard focus.
    Q_PROPERTY(QColor cursorFocused READ cursorFocused NOTIFY changed)
    Q_PROPERTY(QColor cursorUnfocused READ cursorUnfocused NOTIFY changed)
    // The states of a session that stand out; the others take `text`.
    Q_PROPERTY(QColor stateWorking READ stateWorking NOTIFY changed)
    Q_PROPERTY(QColor stateBlocked READ stateBlocked NOTIFY changed)
    Q_PROPERTY(QColor stateFailed READ stateFailed NOTIFY changed)
    // The light style (design.md §18). The canvas lies behind the
    // cards, the surface is a card, the line is the hairline around a card and
    // between the parts of one.
    Q_PROPERTY(QColor canvas READ canvas NOTIFY changed)
    Q_PROPERTY(QColor surface READ surface NOTIFY changed)
    Q_PROPERTY(QColor line READ line NOTIFY changed)
    // The divider between two panels: darker than the line, still flat.
    Q_PROPERTY(QColor divider READ divider NOTIFY changed)
    // A selected row, a chosen filter, a hovered item of a list.
    Q_PROPERTY(QColor selectedBackground READ selectedBackground NOTIFY changed)
    Q_PROPERTY(QColor hoverBackground READ hoverBackground NOTIFY changed)
    // The focus ring, and the colour of what asks for attention (a waiting
    // session).
    Q_PROPERTY(QColor focus READ focus NOTIFY changed)
    // The two presets of settings.focusColor: the `focus` of the theme itself
    // (Base) and the fixed dark colour (Contrast) as hex texts, not colour
    // tokens, for the settings window to show what each one is.
    Q_PROPERTY(QString focusBaseText READ focusBaseText NOTIFY changed)
    Q_PROPERTY(QString focusContrastText READ focusContrastText CONSTANT)
    // The swatches of the settings window for the focus ring colour, as hex
    // texts (FOCUS_SWATCHES).
    Q_PROPERTY(QStringList focusSwatches READ focusSwatches CONSTANT)
    Q_PROPERTY(QColor attention READ attention NOTIFY changed)
    // The primary button: normal, hovered, and its text.
    Q_PROPERTY(QColor primary READ primary NOTIFY changed)
    Q_PROPERTY(QColor primaryHover READ primaryHover NOTIFY changed)
    Q_PROPERTY(QColor primaryText READ primaryText NOTIFY changed)
    // The primary button pressed; the destructive one under the mouse; a
    // control pressed.
    Q_PROPERTY(QColor primaryPressed READ primaryPressed NOTIFY changed)
    Q_PROPERTY(QColor errorHover READ errorHover NOTIFY changed)
    Q_PROPERTY(QColor errorPressed READ errorPressed NOTIFY changed)
    Q_PROPERTY(QColor pressedBackground READ pressedBackground NOTIFY changed)
    Q_PROPERTY(QColor searchMatch READ searchMatch NOTIFY changed)
    Q_PROPERTY(QColor codeBackground READ codeBackground NOTIFY changed)
    // The bubble of a request in the chat.
    Q_PROPERTY(QColor promptBackground READ promptBackground NOTIFY changed)
    // The border of a field or a combo box: 3:1 against its neighbour.
    Q_PROPERTY(QColor controlBorder READ controlBorder NOTIFY changed)
    // The shadow of a popup (drawn at a low opacity) and the dim under a modal
    // one.
    Q_PROPERTY(QColor shadow READ shadow NOTIFY changed)
    Q_PROPERTY(QColor scrim READ scrim NOTIFY changed)
    // Sizes in logical pixels: the radii, the spaces of the window and of a
    // list, the rings of the focus. Constants of the style, not of a theme.
    Q_PROPERTY(int radiusCard READ radiusCard CONSTANT)
    // How far a square of cells must stay from the edge of a card, so that the
    // focus ring, drawn inside the card over its edge, does not cover it.
    Q_PROPERTY(int cornerInset READ cornerInset CONSTANT)
    Q_PROPERTY(int radiusControl READ radiusControl CONSTANT)
    Q_PROPERTY(int radiusSmall READ radiusSmall CONSTANT)
    // The steps of the 4-grid: inside a control, and between controls of a
    // group.
    Q_PROPERTY(int spaceSmall READ spaceSmall CONSTANT)
    Q_PROPERTY(int space READ space CONSTANT)
    Q_PROPERTY(int windowMargin READ windowMargin CONSTANT)
    Q_PROPERTY(int panelGap READ panelGap CONSTANT)
    // The text column of the chat, in characters of its row font, and the
    // radius of the bubble of a request.
    Q_PROPERTY(int readableColumns READ readableColumns CONSTANT)
    Q_PROPERTY(int bubbleRadius READ bubbleRadius CONSTANT)
    Q_PROPERTY(int panelPadding READ panelPadding CONSTANT)
    Q_PROPERTY(int panelCloseReserve READ panelCloseReserve CONSTANT)
    Q_PROPERTY(int rowHeight READ rowHeight CONSTANT)
    Q_PROPERTY(int rowGap READ rowGap CONSTANT)
    // The least heights of a button or a menu item, a field, and a button of
    // a picture only; a control with text is `Math.max` of one of them and
    // its text with the paddings (21-ui.md, "Плотность").
    Q_PROPERTY(int controlHeight READ controlHeight CONSTANT)
    Q_PROPERTY(int fieldHeight READ fieldHeight CONSTANT)
    // A button of the chips of a tab strip, a little lower than a button.
    Q_PROPERTY(int compactControlHeight READ compactControlHeight CONSTANT)
    Q_PROPERTY(int iconButtonSize READ iconButtonSize CONSTANT)
    Q_PROPERTY(int focusRingWidth READ focusRingWidth CONSTANT)
    Q_PROPERTY(int cursorRingWidth READ cursorRingWidth CONSTANT)
    // The type scale: uiFont at a ratio of its size (and at a weight), so it
    // follows settings.uiFont and settings.uiFontSize like uiFont. The title of
    // a panel, the title of the terminal, a row and a button, the meta line and
    // the filters, the small meta line.
    Q_PROPERTY(QFont titleFont READ titleFont NOTIFY changed)
    Q_PROPERTY(QFont headingFont READ headingFont NOTIFY changed)
    Q_PROPERTY(QFont groupFont READ groupFont NOTIFY changed)
    Q_PROPERTY(QFont rowFont READ rowFont NOTIFY changed)
    Q_PROPERTY(QFont metaFont READ metaFont NOTIFY changed)
    Q_PROPERTY(QFont smallFont READ smallFont NOTIFY changed)
    // The font of the terminals; the default is DefaultTerminalFont().
    Q_PROPERTY(QFont terminalFont READ terminalFont NOTIFY changed)
    // Which Option keys act as Alt in the terminals on macOS: "off", "left",
    // "right" or "both" (settings.macosOptionAsAlt, "left" without it or
    // with a value that is not one of these, which is a problem).
    Q_PROPERTY(
        QString terminalOptionAsAlt READ terminalOptionAsAlt NOTIFY changed)
    // The font of the window: the application's default font, or the family of
    // settings.uiFont (the terminal's, for "Same as terminal"), at the size of
    // settings.uiFontSize if there is one. The window (Main.qml) takes it as
    // its `font`, which the Controls and the Labels below it inherit; a plain
    // Text does not, so the panels use Label.
    Q_PROPERTY(QFont uiFont READ uiFont NOTIFY changed)
    // How many times larger the font of the interface is than the default one
    // (1 at the default size or below, 2 at twice it): the marks of a control
    // (the arrow of a box, the knob of a switch, the tick) grow by it.
    Q_PROPERTY(qreal fontScale READ fontScale NOTIFY changed)
    // The fonts without settings, read once at start (a system font changed
    // later shows after a restart): what an empty field of the settings
    // window stands for, for display only.
    Q_PROPERTY(QFont defaultTerminalFont READ defaultTerminalFont CONSTANT)
    Q_PROPERTY(QFont defaultUiFont READ defaultUiFont CONSTANT)
    // What is wrong with the settings that the theme reads (the fonts and
    // settings.focusColor): a list of {setting, text}, `setting` being the key
    // of the settings document (terminalFont, uiFontSize, focusColor) and
    // `text` the reason; empty when nothing is. The window shows the texts in
    // the strip of problems, and the settings window each under its field.
    Q_PROPERTY(
        QVariantList settingsProblems READ settingsProblems NOTIFY changed)
    // The colours of the categories, eight, indexed by the model's colorIndex.
    Q_PROPERTY(QVariantList categories READ categories NOTIFY changed)
    // The connection banner: normal, refused, and the text of the normal one
    // (a refusal and a failed start are in `error`).
    Q_PROPERTY(QColor bannerBackground READ bannerBackground NOTIFY changed)
    Q_PROPERTY(QColor bannerRefusedBackground READ bannerRefusedBackground
                   NOTIFY changed)
    Q_PROPERTY(QColor bannerText READ bannerText NOTIFY changed)
    // The strip of problems of the window.
    Q_PROPERTY(QColor problemsBackground READ problemsBackground NOTIFY changed)
    Q_PROPERTY(QColor problemsText READ problemsText NOTIFY changed)
    // A warning and an error on a panel; an error on the window.
    Q_PROPERTY(QColor warning READ warning NOTIFY changed)
    Q_PROPERTY(QColor error READ error NOTIFY changed)
    Q_PROPERTY(QColor windowError READ windowError NOTIFY changed)

public:
    // The default theme. Without its resource every token is invalid, and a
    // warning says so.
    explicit Theme(QObject* parent = nullptr);

    // Puts the tokens of the object over the current ones; a key the theme
    // does not know, and a value that is not a colour, are ignored with a
    // warning (`categories` takes an array of exactly eight colours). `changed`
    // follows if any token took a new value. The terminal tokens are checked
    // together, as ParseTerminalColors reads them: a bad one gives all the
    // terminal colours the default theme's (as roostd does);
    // terminalColorsChanged follows if the terminal colours changed. Returns
    // whether every key was taken.
    bool load(const QJsonObject& tokens);

    // The theme that the settings document names (settings.theme), all of its
    // tokens over the default ones; an unknown theme is the default one, with
    // a warning. Returns the id of the theme taken.
    QString follow(const QJsonObject& settings);

    // The fonts that the settings document names, over the default ones. A
    // family that is not installed or not monospace, and a size outside
    // MIN_FONT_SIZE..MAX_FONT_SIZE, are the defaults with an entry in
    // settingsProblems (and a warning). `changed` follows if a font or a
    // problem changed.
    void followFonts(const QJsonObject& settings);

    // The colours of the terminals, from the terminal tokens.
    const TerminalColors& terminalColors() const { return TerminalColors_; }

    QColor windowBackground() const { return WindowBackground_; }
    QColor windowText() const { return WindowText_; }
    QColor controlBackground() const { return ControlBackground_; }
    QColor inputBackground() const { return InputBackground_; }
    QColor panelBackground() const { return PanelBackground_; }
    QColor overlayBackground() const { return OverlayBackground_; }
    QColor text() const { return Text_; }
    QColor textStrong() const { return TextStrong_; }
    QColor textSecondary() const { return TextSecondary_; }
    QColor textMuted() const { return TextMuted_; }
    QColor accent() const { return Accent_; }
    QColor accentTint() const { return AccentTint_; }
    QColor selection() const { return Selection_; }
    QColor cursorFocused() const { return CursorFocused_; }
    QColor cursorUnfocused() const { return CursorUnfocused_; }
    QColor stateWorking() const { return StateWorking_; }
    QColor stateBlocked() const { return StateBlocked_; }
    QColor stateFailed() const { return StateFailed_; }
    QColor canvas() const { return Canvas_; }
    QColor surface() const { return Surface_; }
    QColor line() const { return Line_; }
    QColor divider() const { return Divider_; }
    QColor selectedBackground() const { return SelectedBackground_; }
    QColor hoverBackground() const { return HoverBackground_; }
    QColor focus() const { return Focus_; }
    QString focusBaseText() const { return FocusBase_.name(); }
    QString focusContrastText() const { return FOCUS_CONTRAST_COLOR; }
    static QStringList focusSwatches() { return FOCUS_SWATCHES; }
    QColor attention() const { return Attention_; }
    QColor primary() const { return Primary_; }
    QColor primaryHover() const { return PrimaryHover_; }
    QColor primaryText() const { return PrimaryText_; }
    QColor primaryPressed() const { return PrimaryPressed_; }
    QColor errorHover() const { return ErrorHover_; }
    QColor errorPressed() const { return ErrorPressed_; }
    QColor pressedBackground() const { return PressedBackground_; }
    QColor searchMatch() const { return SearchMatch_; }
    QColor codeBackground() const { return CodeBackground_; }
    QColor promptBackground() const { return PromptBackground_; }
    QColor controlBorder() const { return ControlBorder_; }
    QColor shadow() const { return Shadow_; }
    QColor scrim() const { return Scrim_; }
    static constexpr int radiusCard() { return 12; }
    // radiusCard * (1 - 1/sqrt(2)) rounded up, and a pixel: more than the ring.
    static constexpr int cornerInset() {
        constexpr double off = radiusCard() * (1.0 - 0.70710678118654752440);
        constexpr int whole = static_cast<int>(off);
        return whole + (off > whole ? 1 : 0) + 1;
    }
    static constexpr int radiusControl() { return 6; }
    static constexpr int radiusSmall() { return 5; }
    static constexpr int spaceSmall() { return 4; }
    static constexpr int space() { return 8; }
    static constexpr int windowMargin() { return 16; }
    static constexpr int panelGap() { return 12; }
    static constexpr int readableColumns() { return 100; }
    static constexpr int bubbleRadius() { return 12; }
    static constexpr int panelPadding() { return 16; }
    // The width at the right edge of a panel that the close button of the
    // layout takes (a `space` from the edge, `iconButtonSize`, a `space`
    // before the next control): the controls of a panel's head end before it.
    static constexpr int panelCloseReserve() {
        return space() + iconButtonSize() + space();
    }
    static constexpr int rowHeight() { return 56; }
    static constexpr int rowGap() { return 3; }
    static constexpr int controlHeight() { return 34; }
    static constexpr int fieldHeight() { return 38; }
    static constexpr int compactControlHeight() { return 32; }
    static constexpr int iconButtonSize() { return 28; }
    static constexpr int focusRingWidth() { return 3; }
    static constexpr int cursorRingWidth() { return 2; }
    // The font with another weight, and the digits of one width if asked; all
    // else in it, the size in points (fractions too) or in pixels among it, is
    // as it was. For an item that needs a theme font and a weight of its own:
    // `font:` cannot be combined with `font.weight:` on one item, and the
    // pieces of a font in QML cannot tell a size in pixels from one in points.
    Q_INVOKABLE static QFont withWeight(const QFont& font, int weight,
                                        bool tabularDigits = false);
    // The size of a font as a text for the settings: "13 pt" ("13.5 pt" for a
    // fraction, never "13.0 pt"), or "17 px" for a font sized in pixels.
    Q_INVOKABLE static QString sizeText(const QFont& font);
    // The families the terminal font can be set to, for the list of the
    // settings (InstalledMonospaceFamilies): built at each call, so QML calls
    // it when the list opens.
    Q_INVOKABLE static QStringList monospaceFamilies();
    // The families the window font can be set to: all installed ones, not only
    // the monospace, without the hidden ones (a name that starts with a dot).
    Q_INVOKABLE static QStringList fontFamilies();
    // Whether the family is one of them (IsInstalledMonospaceFamily); the
    // generic "monospace" is not.
    Q_INVOKABLE static bool isMonospaceFamily(const QString& family);
    // Whether the window font takes the family: the check followFonts makes
    // (QFontDatabase::hasFamily, so the case does not matter and a hidden
    // family counts), not membership in fontFamilies().
    Q_INVOKABLE static bool hasFontFamily(const QString& family);
    QFont titleFont() const;
    QFont headingFont() const;
    QFont groupFont() const;
    QFont rowFont() const;
    QFont metaFont() const;
    QFont smallFont() const;
    QFont terminalFont() const { return TerminalFont_; }
    QString terminalOptionAsAlt() const { return TerminalOptionAsAlt_; }
    QFont uiFont() const { return UiFont_; }
    qreal fontScale() const {
        const qreal base = DefaultUiFont_.pointSizeF();
        return base > 0 && UiFont_.pointSizeF() > base
                   ? UiFont_.pointSizeF() / base
                   : 1.0;
    }
    QFont defaultTerminalFont() const { return DefaultTerminalFont_; }
    QFont defaultUiFont() const { return DefaultUiFont_; }
    QVariantList settingsProblems() const;
    QVariantList categories() const { return Categories_; }
    QColor bannerBackground() const { return BannerBackground_; }
    QColor bannerRefusedBackground() const { return BannerRefusedBackground_; }
    QColor bannerText() const { return BannerText_; }
    QColor problemsBackground() const { return ProblemsBackground_; }
    QColor problemsText() const { return ProblemsText_; }
    QColor warning() const { return Warning_; }
    QColor error() const { return Error_; }
    QColor windowError() const { return WindowError_; }

signals:
    void changed();
    // The terminal colours are others now (changed follows).
    void terminalColorsChanged();

private:
    // Puts the focus colour of settings.focusColor into `tokens` (the theme's
    // tokens, which the colours of the FOCUS_PAIRS table are read from) and
    // keeps the problems of it, with the contrast warning of the worst pair.
    // Returns whether they are others than before.
    bool followFocus(const QJsonObject& settings, QJsonObject& tokens);
    // Takes `fresh` for the problems of the focus colour (or, if not `focus`,
    // of the fonts) and keeps the others as they are; the fonts come first.
    // Returns whether the list is another than before; a warning for each
    // entry of `fresh` if so.
    bool setProblems(const QList<SettingProblem>& fresh, bool focus);

    QColor WindowBackground_;
    QColor WindowText_;
    QColor ControlBackground_;
    QColor InputBackground_;
    QColor PanelBackground_;
    QColor OverlayBackground_;
    QColor Text_;
    QColor TextStrong_;
    QColor TextSecondary_;
    QColor TextMuted_;
    QColor Accent_;
    QColor AccentTint_;
    QColor Selection_;
    QColor CursorFocused_;
    QColor CursorUnfocused_;
    QColor StateWorking_;
    QColor StateBlocked_;
    QColor StateFailed_;
    QColor Canvas_;
    QColor Surface_;
    QColor Line_;
    QColor Divider_;
    QColor SelectedBackground_;
    QColor HoverBackground_;
    QColor Focus_;
    // The `focus` that the theme has, before settings.focusColor.
    QColor FocusBase_;
    QColor Attention_;
    QColor Primary_;
    QColor PrimaryHover_;
    QColor PrimaryText_;
    QColor PrimaryPressed_;
    QColor ErrorHover_;
    QColor ErrorPressed_;
    QColor PressedBackground_;
    QColor SearchMatch_;
    QColor CodeBackground_;
    QColor PromptBackground_;
    QColor ControlBorder_;
    QColor Shadow_;
    QColor Scrim_;
    QVariantList Categories_;
    QColor BannerBackground_;
    QColor BannerRefusedBackground_;
    QColor BannerText_;
    QColor ProblemsBackground_;
    QColor ProblemsText_;
    QColor Warning_;
    QColor Error_;
    QColor WindowError_;
    // The terminal tokens as the themes gave them, laid over one another, and
    // what they parse to.
    QJsonObject TerminalTokens_;
    TerminalColors TerminalColors_;
    // The fonts of the settings; the defaults they start from are taken once.
    QFont DefaultTerminalFont_;
    QFont DefaultUiFont_;
    QFont TerminalFont_;
    QString TerminalOptionAsAlt_ = QStringLiteral("left");
    QFont UiFont_;
    QList<SettingProblem> Problems_;
};

}  // namespace roost
