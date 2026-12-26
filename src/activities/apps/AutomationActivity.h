#pragma once
#include <cstdint>
#include <vector>
#include "activities/Activity.h"
#include "util/AutomationService.h"
#include "util/ButtonNavigator.h"

class AutomationActivity final : public Activity {
 public:
  explicit AutomationActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Automation", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum State { RULE_LIST, EDIT_TRIGGER, EDIT_VALUE, EDIT_ACTION, CONFIRM_DELETE };
  State state = RULE_LIST;

  using Rule = automation::Rule;  // shared with the rule runner (same file layout)

  std::vector<Rule> rules;
  static constexpr int MAX_RULES = automation::MAX_RULES;
  int ruleIndex = 0;
  int editFieldIndex = 0;
  ButtonNavigator buttonNavigator;

  // Editing state
  Rule editRule = {};

  static constexpr const char* RULES_PATH = automation::RULES_PATH;
  char msgBuf[32] = {};
  unsigned long msgUntilMs = 0;

  void loadRules();
  void saveRules();
  void renderRuleList() const;
  void renderEditTrigger() const;
  void renderEditAction() const;

  static const char* triggerName(Rule::TriggerType t);
  static const char* actionName(Rule::ActionType a);
};
