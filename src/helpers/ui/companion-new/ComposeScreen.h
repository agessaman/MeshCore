#pragma once

#include <helpers/AdvertDataHelpers.h>
#ifdef UI_T9_PREDICTION
  #include <helpers/ui/PredictiveEditor.h>
#else
  #include <helpers/ui/TextEditor.h>
#endif

// Message editor for boards with a phone keypad. Send picks a channel or favorite contact.
class ComposeScreen : public UIScreen {
  static const int MAX_FAVORITES = 48;
  static const int ID_BYTES = 6;

  struct Dest {
    bool is_channel;
    uint8_t channel_idx;
    uint8_t id[ID_BYTES];   // start of the channel's secret or the contact's public key

    bool operator==(const Dest& other) const {
      return is_channel == other.is_channel && memcmp(id, other.id, ID_BYTES) == 0;
    }
  };

  UITask* _task;
  NodePrefs* _node_prefs;
#ifdef UI_T9_PREDICTION
  PredictiveEditor _editor;
#else
  TextEditor _editor;
#endif
  Dest _dests[MAX_GROUP_CHANNELS + MAX_FAVORITES];
  int _num_dests = 0, _selected = 0;
  Dest _last_dest = {true, 0, {0}};
  bool _picking = false;
  int _columns = 21;   // characters per line, as last drawn

  void loadDests() {
    BaseChatMesh* mesh = _task->getMesh();
    _num_dests = 0;
    ChannelDetails channel;
    for (int i = 0; i < MAX_GROUP_CHANNELS && mesh->getChannel(i, channel); i++) {
      if (!channel.name[0]) continue;
      Dest& dest = _dests[_num_dests++];
      dest.is_channel = true;
      dest.channel_idx = i;
      memcpy(dest.id, channel.channel.secret, ID_BYTES);
    }
    ContactInfo contact;
    int favorites = 0;
    for (int i = 0; favorites < MAX_FAVORITES && mesh->getContactByIdx(i, contact); i++) {
      if (contact.type != ADV_TYPE_CHAT || !contact.isFav()) continue;
      Dest& dest = _dests[_num_dests++];
      dest.is_channel = false;
      memcpy(dest.id, contact.id.pub_key, ID_BYTES);
      favorites++;
    }
    _selected = 0;
    for (int i = 0; i < _num_dests; i++) {
      if (_dests[i] == _last_dest) _selected = i;
    }
  }

  // False if the app has since put another channel in that slot.
  bool getChannel(const Dest& dest, ChannelDetails& channel) {
    return _task->getMesh()->getChannel(dest.channel_idx, channel) && channel.name[0] &&
           memcmp(channel.channel.secret, dest.id, ID_BYTES) == 0;
  }

  // Channel messages carry our name too.
  int channelTextLimit() const { return MAX_TEXT_LEN - (int)strlen(_node_prefs->node_name) - 2; }

  bool getDestName(const Dest& dest, char* name, size_t size) {
    if (dest.is_channel) {
      ChannelDetails channel;
      if (!getChannel(dest, channel)) return false;
      StrHelper::strncpy(name, channel.name, size);
    } else {
      ContactInfo* contact = _task->getMesh()->lookupContactByPubKey(dest.id, ID_BYTES);
      if (!contact) return false;
      StrHelper::strncpy(name, contact->name, size);
    }
    return true;
  }

  void moveLine(int direction) {
    const char* text = _editor.text();
    const uint16_t len = _editor.length();
    uint16_t previous = 0, start = 0, end;
    while ((end = TextEditor::lineEnd(text, len, start, _columns)) < len && _editor.cursor() >= end) {
      previous = start;
      start = end;
    }
    const uint16_t column = _editor.cursor() - start;
    uint16_t to;
    if (direction < 0) {
      to = start == 0 ? 0 : previous + column < start ? previous + column : start - 1;
    } else if (end >= len) {
      to = len;
    } else {
      const uint16_t next_end = TextEditor::lineEnd(text, len, end, _columns);
      const uint16_t last = next_end < len ? next_end - 1 : len;
      to = end + column < last ? end + column : last;
    }
    while (_editor.cursor() > to) _editor.moveCursor(-1);
    while (_editor.cursor() < to) _editor.moveCursor(1);
  }

  void send() {
    if (_num_dests == 0) return;
    const Dest dest = _dests[_selected];
    if (dest.is_channel && _editor.length() > channelTextLimit()) {   // our name got longer
      char alert[24];
      sprintf(alert, "%d chars too long", _editor.length() - channelTextLimit());
      _task->showAlert(alert, 2000);
      _picking = false;
      return;
    }
    BaseChatMesh* mesh = _task->getMesh();
    const uint32_t timestamp = mesh->getRTCClock()->getCurrentTimeUnique();
    bool sent = false;
    if (dest.is_channel) {
      ChannelDetails channel;
      sent = getChannel(dest, channel) &&
             mesh->sendGroupMessage(timestamp, channel.channel, _node_prefs->node_name, _editor.text(), _editor.length());
      if (sent) _task->showAlert("Sent", 1000);
    } else {
      ContactInfo* contact = mesh->lookupContactByPubKey(dest.id, ID_BYTES);
      uint32_t expected_ack, est_timeout;
      sent = contact && mesh->sendMessage(*contact, timestamp, 0, _editor.text(), expected_ack, est_timeout) != MSG_SEND_FAILED;
      if (sent) _task->awaitAck(expected_ack, est_timeout);
    }
    _picking = false;
    if (!sent) {   // keep the text, so it can be tried again
      _task->showAlert("Send failed", 1500);
      return;
    }
    _last_dest = dest;
    _editor.clear();
    _task->closeComposer();
  }

#ifdef UI_T9_PREDICTION
  // The word choices on the bottom line, starting far enough along to include the current one.
  void renderChoices(DisplayDriver& display) {
    const T9Dictionary::Matches& found = _editor.matches();
    const int y = display.height() - 9;
    display.drawRect(0, y - 2, display.width(), 1);
    const int gap = display.getTextWidth(" ");
    int first = _editor.choice(), width = display.getTextWidth(found.words[first]);
    while (first > 0 && width + gap + display.getTextWidth(found.words[first - 1]) <= display.width()) {
      width += gap + display.getTextWidth(found.words[--first]);
    }
    int x = 0;
    for (int i = first; i < found.count; i++) {
      const int w = display.getTextWidth(found.words[i]);
      if (x + w > display.width()) break;
      if (i == _editor.choice()) {
        display.fillRect(x, y - 1, w, 10);
        display.setColor(UIColor::window_bkg);
      }
      display.setCursor(x, y);
      display.print(found.words[i]);
      display.setColor(UIColor::primary_txt);
      x += w + gap;
    }
  }
#endif

  int renderPicker(DisplayDriver& display) {
    display.setCursor(0, 0);
    display.print("Send to:");
    // the end of the message, as a reminder of what is about to go out
    const int room = display.width() / display.getTextWidth("M") - 10;
    const int len = _editor.length();
    char tail[24];
    snprintf(tail, sizeof(tail), "%s%s", len > room ? ".." : "", _editor.text() + (len > room ? len - room + 2 : 0));
    display.drawTextRightAlign(display.width() - 1, 0, tail);
    display.drawRect(0, 11, display.width(), 1);
    if (_num_dests == 0) {
      display.drawTextCentered(display.width() / 2, 32, "No channels");
      return 1000;
    }
    const int rows = (display.height() - 14) / 10;
    const int first = _selected < rows ? 0 : _selected - rows + 1;
    for (int i = first; i < _num_dests && i < first + rows; i++) {
      const int y = 14 + (i - first) * 10;
      char name[34], filtered[34];
      name[0] = _dests[i].is_channel ? '#' : '@';
      if (!getDestName(_dests[i], &name[1], sizeof(name) - 1)) strcpy(&name[1], "(removed)");
      if (name[1] == '#') memmove(name, &name[1], strlen(name));
      display.translateUTF8ToBlocks(filtered, name, sizeof(filtered));
      if (i == _selected) {
        display.fillRect(0, y - 1, display.width(), 10);
        display.setColor(UIColor::window_bkg);
      }
      display.drawTextEllipsized(2, y, display.width() - 4, filtered);
      display.setColor(UIColor::primary_txt);
    }
    return 1000;
  }

public:
  ComposeScreen(UITask* task, NodePrefs* node_prefs) : _task(task), _node_prefs(node_prefs) { }

  void open() {
    _picking = false;
    _editor.setLimit(channelTextLimit());   // whatever the destination, as it isn't known yet
  }

  void keyReleased() { _editor.release(millis()); }

  void poll() override { _editor.poll(millis()); }

  int render(DisplayDriver& display) override {
    display.setTextSize(1);
    display.setColor(UIColor::primary_txt);
    if (_picking) return renderPicker(display);

    int text_height = display.height();
#ifdef UI_T9_PREDICTION
    if (_editor.hasWord()) {
      renderChoices(display);
      text_height -= 11;
    }
#endif

    char tmp[24];
    display.setCursor(0, 0);
    display.print(_task->isMsgWaiting() ? "New msg waiting" : "Message");
    const TextEditor::Case letter_case = _editor.letterCase();
    sprintf(tmp, "%s %d", letter_case == TextEditor::Case::Upper ? "ABC" : letter_case == TextEditor::Case::Once ? "Abc" : "abc",
            _editor.remaining());
#ifdef UI_T9_PREDICTION
    if (_editor.isPredicting()) {
      memmove(&tmp[3], tmp, strlen(tmp) + 1);
      memcpy(tmp, "T9 ", 3);
    }
#endif
    if (_task->isMsgWaiting()) sprintf(tmp, "%d", _editor.remaining());
    display.drawTextRightAlign(display.width() - 1, 0, tmp);
    display.drawRect(0, 11, display.width(), 1);

    // Scroll so that the line with the cursor is the last one shown.
    const int char_width = display.getTextWidth("M");
    const int columns = _columns = (display.width() - 1) / char_width;
    const int rows = (text_height - 14) / 10;
    const char* text = _editor.text();
    const uint16_t len = _editor.length(), cursor = _editor.cursor();
    int cursor_line = 0;
    uint16_t start = 0, end;
    while ((end = TextEditor::lineEnd(text, len, start, columns)) < len && cursor >= end) {
      start = end;
      cursor_line++;
    }
    start = 0;
    for (int line = 0; line < cursor_line + rows; line++) {
      end = TextEditor::lineEnd(text, len, start, columns);
      const int y = 14 + (line - (cursor_line < rows ? 0 : cursor_line - rows + 1)) * 10;
      if (y >= 14 && y + 8 <= text_height) {
        char row[64];
        StrHelper::strncpy(row, &text[start], end - start + 1 < (int)sizeof(row) ? end - start + 1 : sizeof(row));
        display.setCursor(0, y);
        display.print(row);
        if (line == cursor_line) {
          const int x = (cursor - start) * char_width;
#ifdef UI_T9_PREDICTION
          if (_editor.hasWord()) {
            const int from = _editor.wordStart() > start ? _editor.wordStart() - start : 0;
            display.fillRect(from * char_width, y + 8, x - from * char_width - 1, 1);
          }
#endif
          if (_editor.isCycling(millis())) {
            display.fillRect(x - char_width, y + 8, char_width - 1, 1);
          } else {
            display.fillRect(x, y - 1, 1, 9);
          }
        }
      }
      if (end >= len) break;
      start = end;
    }
    return display.isEink() ? 1000 : 250;
  }

  bool handleInput(char c) override {
    if (_picking) {
      if (c == KEY_UP || c == KEY_LEFT || c == '2') {
        if (_selected > 0) _selected--;
      } else if (c == KEY_DOWN || c == KEY_RIGHT || c == '8') {
        if (_selected < _num_dests - 1) _selected++;
      } else if (c == KEY_ENTER || c == '5') {
        send();
      } else if (c == KEY_CANCEL || c == '\b') {
        _picking = false;
      }
      return true;
    }

    if ((c >= '0' && c <= '9') || c == '*' || c == '#') {
      if (!_editor.press(c, millis())) _task->showAlert("Message full", 800);
    } else if (c == '\b') {
      _editor.backspace();
    } else if (c == KEY_LEFT) {
      _editor.moveCursor(-1);
    } else if (c == KEY_RIGHT) {
      _editor.moveCursor(1);
#ifdef UI_T9_PREDICTION
    } else if ((c == KEY_UP || c == KEY_DOWN) && _editor.hasWord()) {
      _editor.choose(c == KEY_UP ? -1 : 1);
#endif
    } else if (c == KEY_UP || c == KEY_DOWN) {
      moveLine(c == KEY_UP ? -1 : 1);
    } else if (c == KEY_ENTER) {
#ifdef UI_T9_PREDICTION
      _editor.finish();
#endif
      if (_editor.length() > 0) {
        loadDests();
        _picking = true;
      }
    } else if (c == KEY_CANCEL) {   // the text is kept for next time
      _task->closeComposer();
    } else {
      return false;
    }
    return true;
  }
};
