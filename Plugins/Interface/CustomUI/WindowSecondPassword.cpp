#include "Controls.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Login/UISecondPasswordEditWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include <algorithm>

namespace {
  // Render the game's shuffled keys, not a second PIN input. No digit sequence ever enters a data model.
  class Keypad final : public cui::ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& root) const override {
      auto& w = static_cast<UISecondPasswordInputWnd&>(root);
      cui::Hash h;
      if (!w.instructionText) return 0;
      h.Add(w.instructionText->text);
      h.Add(w.activeInputY);
      h.Add(w.inputDigitCount);
      h.Add(w.passwordLength);
      auto add = [&](UIButton* button) {
        h.Add(button->geometry.id);
        h.Add(button->geometry.x);
        h.Add(button->geometry.y);
        h.Add(button->geometry.visible);
        h.Add(button->Disabled());
      };
      for (auto* button : w.keypadButtons) add(button);
      for (auto* button : w.actionButtons) add(button);
      return h.value;
    }
    void Build(cui::Controls& c, UIWindow& root) override {
      auto& w = static_cast<UISecondPasswordInputWnd&>(root);
      if (!w.instructionText) return;
      c.Rich(cui::RichText(w.instructionText->text.c_str()));
      c.Rich(cui::RichText(LookupMessage(MSI_SECOND_PASSWORD_INFO_2)));
      const char* prompt = w.activeInputY == w.newPasswordY ? "New PIN" : w.activeInputY == w.confirmPasswordY ? "Confirm PIN" : "Current PIN";
      c.Label(std::string(prompt) + "   " + std::string(std::min(w.inputDigitCount, w.passwordLength), '*') + "   / " + std::to_string(w.passwordLength));
      int order[11] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
      std::sort(order, order + 11, [&](int a, int b) {
        auto& x = w.keypadButtons[a]->geometry;
        auto& y = w.keypadButtons[b]->geometry;
        return x.y == y.y ? x.x < y.x : x.y < y.y;
      });
      auto key = [&](bool action, int index, const std::string& label) {
        auto* button = action ? w.actionButtons[index] : w.keypadButtons[index];
        if (!button->geometry.visible) return;
        c.Button(label, [action, index](UIWindow& window) {
          auto& pad = static_cast<UISecondPasswordInputWnd&>(window);
          auto* b = action ? pad.actionButtons[index] : pad.keypadButtons[index];
          if (b->geometry.visible && !b->Disabled()) window.SendMsg(b, UM_COMMAND, b->geometry.id, 0, 0, 0);
        }, !button->Disabled());
      };
      int row = -1;
      for (int i : order) {
        auto& g = w.keypadButtons[i]->geometry;
        if (row != g.y) {
          if (row != -1) c.EndRow();
          row = g.y;
          c.BeginRow();
        }
        key(false, i, i == 10 ? "Reset" : std::to_string(g.id - ID_STORE_PASSWORD_NUM0));
      }
      c.EndRow();
      c.BeginRow();
      const char* labels[] = {"Confirm", "Change PIN", "Disable PIN", "Next", "Cancel"};
      for (int i : {0, 3, 1, 2, 4}) key(true, i, labels[i]);
      c.EndRow();
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeSecondPassword() { return std::make_unique<Keypad>(WID_SECONDPASSWORDINPUTWND, "secondpassword", "Second password"); }
  std::unique_ptr<Window> MakeEditPassword() { return std::make_unique<Keypad>(WID_SECONDPASSWORDEDITWND, "editpassword", "Manage second password"); }
}
