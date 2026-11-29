#include "TerminalView.hpp"
#include "ThemeManager.hpp"
#include "UiLanguage.hpp"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSettings>
#include <QWheelEvent>

#include <algorithm>
#include <limits>

TerminalView::TerminalView(QWidget* parent) : QAbstractScrollArea(parent) {
    setObjectName("terminalOutput");
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setMouseTracking(true);
    setAttribute(Qt::WA_InputMethodEnabled);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    updateMetrics();
    terminal_ = vterm_new(rows_, columns_);
    vterm_set_utf8(terminal_, 1);
    vterm_output_set_callback(terminal_, output, this);
    screen_ = vterm_obtain_screen(terminal_);
    static const VTermScreenCallbacks callbacks = {damage,  nullptr,  moveCursor, property,    nullptr,
                                                   nullptr, pushLine, popLine,    clearHistory};
    vterm_screen_set_callbacks(screen_, &callbacks, this);
    vterm_screen_enable_altscreen(screen_, 1);
    vterm_screen_reset(screen_, 1);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), qOverload<>(&QWidget::update));
}

TerminalView::~TerminalView() {
    vterm_free(terminal_);
}

void TerminalView::updateMetrics() {
    terminalFont_ =
        QFont(QSettings()
                  .value("editor/fontFamily", QFontDatabase::systemFont(QFontDatabase::FixedFont).family())
                  .toString());
    terminalFont_.setStyleHint(QFont::TypeWriter);
    terminalFont_.setFixedPitch(true);
    terminalFont_.setPixelSize(qRound(14 * tsui::ThemeManager::scale()));
    const QFontMetrics metrics(terminalFont_, viewport());

    cellWidth_ = std::max(1, metrics.horizontalAdvance('M'));
    cellHeight_ = std::max(1, metrics.height() + 2);
}

void TerminalView::output(const char* data, size_t size, void* user) {
    auto* self = static_cast<TerminalView*>(user);
    if (self->write)
        self->write(QByteArray(data, static_cast<qsizetype>(size)));
}

int TerminalView::damage(VTermRect, void* user) {
    static_cast<TerminalView*>(user)->viewport()->update();
    return 1;
}

int TerminalView::moveCursor(VTermPos pos, VTermPos, int visible, void* user) {
    auto* self = static_cast<TerminalView*>(user);
    self->cursor_ = pos;
    self->cursorVisible_ = visible;
    self->viewport()->update();
    return 1;
}

int TerminalView::property(VTermProp prop, VTermValue* value, void* user) {
    auto* self = static_cast<TerminalView*>(user);
    if (prop == VTERM_PROP_CURSORVISIBLE)
        self->cursorVisible_ = value->boolean;
    if (prop == VTERM_PROP_ALTSCREEN) {
        self->alternate_ = value->boolean;
        self->scrollRange(true);
    }
    if (prop == VTERM_PROP_MOUSE)
        self->mouseTracking_ = value->number != VTERM_PROP_MOUSE_NONE;
    if (prop == VTERM_PROP_TITLE) {
        const auto fragment = value->string;
        if (fragment.initial)
            self->titleBuffer_.clear();
        if (self->titleBuffer_.size() + static_cast<qsizetype>(fragment.len) <= 4096)
            self->titleBuffer_.append(fragment.str, static_cast<qsizetype>(fragment.len));
        if (fragment.final && self->titleChanged)
            self->titleChanged(QString::fromUtf8(self->titleBuffer_));
    }

    return 1;
}

int TerminalView::clearHistory(void* user) {
    auto* self = static_cast<TerminalView*>(user);
    self->history_.clear();
    self->anchor_ = self->selection_ = QPoint(-1, -1);
    self->scrollRange(true);
    return 1;
}

int TerminalView::pushLine(int cols, const VTermScreenCell* cells, void* user) {
    auto* self = static_cast<TerminalView*>(user);
    self->history_.emplace_back(cells, cells + cols);
    if (self->history_.size() > static_cast<size_t>(self->historyLimit_)) {
        self->history_.pop_front();
        self->anchor_.setY(self->anchor_.y() - 1);
        self->selection_.setY(self->selection_.y() - 1);
    }
    return 1;
}

int TerminalView::popLine(int cols, VTermScreenCell* cells, void* user) {
    auto* self = static_cast<TerminalView*>(user);
    if (self->history_.empty())
        return 0;
    const auto& line = self->history_.back();
    std::fill(cells, cells + cols, VTermScreenCell{});
    std::copy_n(line.begin(), std::min(cols, static_cast<int>(line.size())), cells);
    self->history_.pop_back();
    return 1;
}

void TerminalView::scrollRange(bool follow) {
    auto* bar = verticalScrollBar();
    bar->setRange(0, alternate_ ? 0 : static_cast<int>(history_.size()));
    bar->setPageStep(rows_);
    if (follow)
        bar->setValue(bar->maximum());
}

void TerminalView::feed(const QByteArray& bytes) {
    const bool follow = verticalScrollBar()->value() == verticalScrollBar()->maximum();
    vterm_input_write(terminal_, bytes.constData(), static_cast<size_t>(bytes.size()));
    vterm_screen_flush_damage(screen_);
    scrollRange(follow);
    viewport()->update();
}

void TerminalView::reset() {
    history_.clear();
    anchor_ = selection_ = QPoint(-1, -1);
    alternate_ = false;
    vterm_screen_reset(screen_, 1);
    scrollRange(true);
    viewport()->update();
}

void TerminalView::sendKey(VTermKey key) {
    vterm_keyboard_key(terminal_, key, VTERM_MOD_NONE);
}

bool TerminalView::cellAt(int row, int column, VTermScreenCell& cell) const {
    const int history = alternate_ ? 0 : static_cast<int>(history_.size());
    if (row < 0 || column < 0)
        return false;
    if (row < history) {
        const auto& line = history_[static_cast<size_t>(row)];
        if (column >= line.size())
            return false;
        cell = line[column];
        return true;
    }
    return row - history < rows_ && column < columns_ &&
           vterm_screen_get_cell(screen_, {row - history, column}, &cell);
}

static QString cellText(const VTermScreenCell& cell) {
    QString result;
    for (auto code : cell.chars) {
        if (!code || code == std::numeric_limits<uint32_t>::max())
            break;
        const char32_t character = code;
        result += QString::fromUcs4(&character, 1);
    }
    return result.isEmpty() ? QString(" ") : result;
}

void TerminalView::paintEvent(QPaintEvent*) {
    QPainter painter(viewport());
    const auto background = tsui::ThemeManager::color(tsui::Role::Editor);
    const auto foreground = tsui::ThemeManager::color(tsui::Role::Text);
    painter.fillRect(viewport()->rect(), background);
    auto start = anchor_, end = selection_;
    if (std::pair(start.y(), start.x()) > std::pair(end.y(), end.x()))
        std::swap(start, end);
    const auto convert = [this](VTermColor value) {
        vterm_screen_convert_color_to_rgb(screen_, &value);
        return QColor(value.rgb.red, value.rgb.green, value.rgb.blue);
    };
    const int ascent = QFontMetrics(terminalFont_, viewport()).ascent();
    const int offset = verticalScrollBar()->value();
    for (int row = 0; row < rows_; ++row) {
        for (int col = 0; col < columns_; ++col) {
            VTermScreenCell cell{};
            if (!cellAt(offset + row, col, cell) || cell.chars[0] == std::numeric_limits<uint32_t>::max())
                continue;
            auto fg = VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) ? foreground : convert(cell.fg);
            auto bg = VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) ? background : convert(cell.bg);
            if (cell.attrs.reverse)
                std::swap(fg, bg);
            const auto at = std::pair(offset + row, col);
            if (start.y() >= 0 && at >= std::pair(start.y(), start.x()) && at < std::pair(end.y(), end.x()))
                bg = tsui::ThemeManager::color(tsui::Role::Selection);
            const QRect rect(10 + col * cellWidth_, 8 + row * cellHeight_,
                             cellWidth_ * std::max(1, int(cell.width)), cellHeight_);
            painter.fillRect(rect, bg);
            auto face = terminalFont_;
            face.setBold(cell.attrs.bold);
            face.setItalic(cell.attrs.italic);
            face.setUnderline(cell.attrs.underline);
            face.setStrikeOut(cell.attrs.strike);
            painter.setFont(face);
            painter.setPen(fg);
            painter.drawText(rect.left(), rect.top() + ascent + 1, cellText(cell));
        }
    }
    const int cursorRow = cursor_.row + (alternate_ ? 0 : static_cast<int>(history_.size())) - offset;
    if (cursorVisible_ && cursorRow >= 0 && cursorRow < rows_) {
        painter.setPen(tsui::ThemeManager::color(tsui::Role::Accent));
        painter.drawRect(10 + cursor_.col * cellWidth_, 8 + cursorRow * cellHeight_, cellWidth_ - 1,
                         cellHeight_ - 1);
    }
}

void TerminalView::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    updateMetrics();
    rows_ = std::max(2, (viewport()->height() - 16) / cellHeight_);
    columns_ = std::max(10, (viewport()->width() - 20) / cellWidth_);
    vterm_set_size(terminal_, rows_, columns_);
    scrollRange(true);
    if (resized)
        resized(rows_, columns_);
}

bool TerminalView::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {
        event->accept();
        return true;
    }
    return QAbstractScrollArea::event(event);
}

void TerminalView::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::Copy) && !selectedText().isEmpty()) {
        QApplication::clipboard()->setText(selectedText());
        return;
    }
    const bool command = event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier);
    if (command && (event->modifiers() & Qt::ShiftModifier) && event->key() == Qt::Key_C) {
        QApplication::clipboard()->setText(selectedText());
        return;
    }
    if ((command && (event->modifiers() & Qt::ShiftModifier) && event->key() == Qt::Key_V) ||
        event->matches(QKeySequence::Paste)) {
        vterm_keyboard_start_paste(terminal_);
        const auto text = QApplication::clipboard()->text().toUcs4();
        for (auto code : text)
            if (code != 27)
                vterm_keyboard_unichar(terminal_, code, VTERM_MOD_NONE);
        vterm_keyboard_end_paste(terminal_);
        return;
    }
    VTermModifier mods = static_cast<VTermModifier>(
        (event->modifiers() & Qt::ShiftModifier ? VTERM_MOD_SHIFT : 0) |
        (event->modifiers() & Qt::AltModifier ? VTERM_MOD_ALT : 0) | (command ? VTERM_MOD_CTRL : 0));
    VTermKey key = VTERM_KEY_NONE;
    switch (event->key()) {
        case Qt::Key_Return:
        case Qt::Key_Enter:
            key = VTERM_KEY_ENTER;
            break;
        case Qt::Key_Backspace:
            key = VTERM_KEY_BACKSPACE;
            break;
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            key = VTERM_KEY_TAB;
            break;
        case Qt::Key_Escape:
            key = VTERM_KEY_ESCAPE;
            break;
        case Qt::Key_Up:
            key = VTERM_KEY_UP;
            break;
        case Qt::Key_Down:
            key = VTERM_KEY_DOWN;
            break;
        case Qt::Key_Left:
            key = VTERM_KEY_LEFT;
            break;
        case Qt::Key_Right:
            key = VTERM_KEY_RIGHT;
            break;
        case Qt::Key_Home:
            key = VTERM_KEY_HOME;
            break;
        case Qt::Key_End:
            key = VTERM_KEY_END;
            break;
        case Qt::Key_Delete:
            key = VTERM_KEY_DEL;
            break;
        case Qt::Key_Insert:
            key = VTERM_KEY_INS;
            break;
        case Qt::Key_PageUp:
            key = VTERM_KEY_PAGEUP;
            break;
        case Qt::Key_PageDown:
            key = VTERM_KEY_PAGEDOWN;
            break;
        default:
            if (event->key() >= Qt::Key_F1 && event->key() <= Qt::Key_F35)
                key = static_cast<VTermKey>(VTERM_KEY_FUNCTION(event->key() - Qt::Key_F1 + 1));
    }
    anchor_ = selection_ = QPoint(-1, -1);
    verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    if (key != VTERM_KEY_NONE)
        vterm_keyboard_key(terminal_, key, mods);
    else if (command && event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
        vterm_keyboard_unichar(terminal_, 'a' + event->key() - Qt::Key_A, mods);
    else
        for (auto code : event->text().toUcs4())
            vterm_keyboard_unichar(terminal_, code, mods);
    event->accept();
}

void TerminalView::inputMethodEvent(QInputMethodEvent* event) {
    for (auto code : event->commitString().toUcs4())
        vterm_keyboard_unichar(terminal_, code, VTERM_MOD_NONE);
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImCursorRectangle)
        return QRect(10 + cursor_.col * cellWidth_, 8 + cursor_.row * cellHeight_, cellWidth_, cellHeight_);
    return QAbstractScrollArea::inputMethodQuery(query);
}

QPoint TerminalView::positionAt(QPoint point) const {
    return QPoint(std::clamp((point.x() - 10) / cellWidth_, 0, columns_),
                  verticalScrollBar()->value() + std::clamp((point.y() - 8) / cellHeight_, 0, rows_ - 1));
}

void TerminalView::mousePressEvent(QMouseEvent* event) {
    if (mouseTracking_ && !(event->modifiers() & Qt::ShiftModifier)) {
        const auto pos = positionAt(event->position().toPoint());
        vterm_mouse_move(terminal_, pos.y(), pos.x(), VTERM_MOD_NONE);
        vterm_mouse_button(terminal_,
                           event->button() == Qt::LeftButton     ? 1
                           : event->button() == Qt::MiddleButton ? 2
                                                                 : 3,
                           true, VTERM_MOD_NONE);
        return;
    }
    if (event->button() == Qt::LeftButton) {
        selecting_ = true;
        anchor_ = selection_ = positionAt(event->position().toPoint());
        setFocus();
        viewport()->update();
    }
}

void TerminalView::mouseMoveEvent(QMouseEvent* event) {
    if (mouseTracking_ && !selecting_) {
        const auto pos = positionAt(event->position().toPoint());
        vterm_mouse_move(terminal_, pos.y(), pos.x(), VTERM_MOD_NONE);
        return;
    }
    if (selecting_) {
        selection_ = positionAt(event->position().toPoint());
        viewport()->update();
    }
}

void TerminalView::mouseReleaseEvent(QMouseEvent* event) {
    if (mouseTracking_ && !selecting_)
        vterm_mouse_button(terminal_,
                           event->button() == Qt::LeftButton     ? 1
                           : event->button() == Qt::MiddleButton ? 2
                                                                 : 3,
                           false, VTERM_MOD_NONE);
    selecting_ = false;
}

void TerminalView::wheelEvent(QWheelEvent* event) {
    if (mouseTracking_ && !(event->modifiers() & Qt::ShiftModifier)) {
        const int button = event->angleDelta().y() > 0 ? 4 : 5;
        for (int i = 0; i < std::max(1, std::abs(event->angleDelta().y()) / 120); ++i) {
            vterm_mouse_button(terminal_, button, true, VTERM_MOD_NONE);
            vterm_mouse_button(terminal_, button, false, VTERM_MOD_NONE);
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

QString TerminalView::selectedText() const {
    auto a = anchor_, b = selection_;
    if (std::pair(a.y(), a.x()) > std::pair(b.y(), b.x()))
        std::swap(a, b);
    if (a.y() < 0)
        return {};
    QString result;
    for (int row = a.y(); row <= b.y(); ++row) {
        QString line;
        for (int col = row == a.y() ? a.x() : 0; col < (row == b.y() ? b.x() : columns_); ++col) {
            VTermScreenCell cell{};
            if (cellAt(row, col, cell) && cell.chars[0] != std::numeric_limits<uint32_t>::max())
                line += cellText(cell);
        }
        if (row < b.y()) {
            while (line.endsWith(' '))
                line.chop(1);
            line += '\n';
        }
        result += line;
    }
    return result;
}

QString TerminalView::screenText() const {
    QString result;
    for (int row = 0; row < rows_; ++row) {
        for (int col = 0; col < columns_; ++col) {
            VTermScreenCell cell{};
            vterm_screen_get_cell(screen_, {row, col}, &cell);
            if (cell.chars[0] != std::numeric_limits<uint32_t>::max())
                result += cellText(cell);
        }
        result += '\n';
    }
    return result;
}

void TerminalView::contextMenuEvent(QContextMenuEvent* event) {
    if (mouseTracking_ && !(event->modifiers() & Qt::ShiftModifier)) {
        event->ignore();
        return;
    }
    QMenu menu(this);
    auto* copy = menu.addAction(UiLanguage::tr("Copy"));
    copy->setEnabled(!selectedText().isEmpty());
    connect(copy, &QAction::triggered, this, [this] { QApplication::clipboard()->setText(selectedText()); });
    auto* paste = menu.addAction(UiLanguage::tr("Paste"));
    connect(paste, &QAction::triggered, this, [this] {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
        keyPressEvent(&key);
    });
    menu.exec(event->globalPos());
}

void TerminalView::changeEvent(QEvent* event) {
    QAbstractScrollArea::changeEvent(event);
    if (event->type() == QEvent::FontChange) {
        updateMetrics();
        if (terminal_) {
            QResizeEvent resized(size(), size());
            resizeEvent(&resized);
        }
    }
    viewport()->update();
}
