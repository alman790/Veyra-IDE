#pragma once
#include <QAbstractScrollArea>
#include <deque>
#include <functional>
#include <vterm.h>

class TerminalView final : public QAbstractScrollArea {
    QFont terminalFont_;
    VTerm* terminal_ = nullptr;
    VTermScreen* screen_ = nullptr;
    std::deque<QVector<VTermScreenCell>> history_;
    int rows_ = 24, columns_ = 80, cellWidth_ = 8, cellHeight_ = 18;
    VTermPos cursor_{};
    QByteArray titleBuffer_;
    bool mouseTracking_ = false;
    bool cursorVisible_ = true, alternate_ = false, selecting_ = false;
    QPoint anchor_{-1, -1}, selection_{-1, -1};
    int historyLimit_ = 10000;
    void updateMetrics();
    QPoint positionAt(QPoint point) const;
    bool cellAt(int row, int column, VTermScreenCell& cell) const;
    QString selectedText() const;
    void scrollRange(bool follow);
    static int damage(VTermRect, void*);
    static int moveCursor(VTermPos, VTermPos, int, void*);
    static int property(VTermProp, VTermValue*, void*);
    static int pushLine(int, const VTermScreenCell*, void*);
    static int clearHistory(void*);
    static int popLine(int, VTermScreenCell*, void*);
    static void output(const char*, size_t, void*);

  public:
    explicit TerminalView(QWidget* parent = nullptr);
    ~TerminalView() override;
    std::function<void(const QByteArray&)> write;
    std::function<void(int, int)> resized;
    std::function<void(const QString&)> titleChanged;
    void feed(const QByteArray& bytes);
    void reset();
    void sendKey(VTermKey key);

    int rows() const {
        return rows_;
    }

    int columns() const {
        return columns_;
    }

    QString screenText() const;

  protected:
    bool event(QEvent* event) override;

    bool focusNextPrevChild(bool) override {
        return false;
    }

    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void changeEvent(QEvent*) override;
};
