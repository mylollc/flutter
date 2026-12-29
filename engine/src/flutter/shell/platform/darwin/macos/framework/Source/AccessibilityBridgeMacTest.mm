// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#import "flutter/shell/platform/darwin/macos/framework/Source/AccessibilityBridgeMac.h"

#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterDartProject_Internal.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterEngine_Internal.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterView.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterViewController_Internal.h"
#include "flutter/testing/autoreleasepool_test.h"
#include "flutter/testing/testing.h"

namespace flutter::testing {

namespace {

class AccessibilityBridgeMacSpy : public AccessibilityBridgeMac {
 public:
  using AccessibilityBridgeMac::OnAccessibilityEvent;

  AccessibilityBridgeMacSpy(__weak FlutterEngine* flutter_engine,
                            __weak FlutterViewController* view_controller)
      : AccessibilityBridgeMac(flutter_engine, view_controller),
        actual_notifications([NSMutableDictionary dictionary]),
        actual_announcements([NSMutableArray array]) {}

  NSMutableDictionary<NSAccessibilityNotificationName, id>* actual_notifications;
  NSMutableArray<NSString*>* actual_announcements;

 private:
  void DispatchMacOSNotification(gfx::NativeViewAccessible native_node,
                                 NSAccessibilityNotificationName mac_notification) override {
    actual_notifications[mac_notification] = native_node;
  }

  void DispatchAnnouncement(NSString* message) override {
    [actual_announcements addObject:message];
  }
};

}  // namespace
}  // namespace flutter::testing

@interface AccessibilityBridgeTestViewController : FlutterViewController
- (std::shared_ptr<flutter::AccessibilityBridgeMac>)createAccessibilityBridgeWithEngine:
    (nonnull FlutterEngine*)engine;
@end

@implementation AccessibilityBridgeTestViewController
- (std::shared_ptr<flutter::AccessibilityBridgeMac>)createAccessibilityBridgeWithEngine:
    (nonnull FlutterEngine*)engine {
  return std::make_shared<flutter::testing::AccessibilityBridgeMacSpy>(engine, self);
}
@end

// A window whose key state the test sets: a window in a test never becomes key.
@interface AccessibilityBridgeTestWindow : NSWindow
@property(nonatomic) BOOL testKeyWindow;
@end

@implementation AccessibilityBridgeTestWindow
- (BOOL)isKeyWindow {
  return self.testKeyWindow;
}
@end

namespace flutter::testing {

namespace {

// Returns an engine configured for the text fixture resource configuration.
FlutterViewController* CreateTestViewController() {
  NSString* fixtures = @(testing::GetFixturesPath());
  FlutterDartProject* project = [[FlutterDartProject alloc]
      initWithAssetsPath:fixtures
             ICUDataPath:[fixtures stringByAppendingString:@"/icudtl.dat"]];
  return [[AccessibilityBridgeTestViewController alloc] initWithProject:project];
}

// Test fixture that instantiates and re-uses a single NSWindow across multiple tests.
//
// Works around: http://www.openradar.me/FB13291861
class AccessibilityBridgeMacWindowTest : public AutoreleasePoolTest {
 public:
  AccessibilityBridgeMacWindowTest() {
    if (!gWindow_) {
      gWindow_ =
          [[AccessibilityBridgeTestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                           styleMask:NSBorderlessWindowMask
                                                             backing:NSBackingStoreBuffered
                                                               defer:NO];
    }
    gWindow_.testKeyWindow = NO;
  }

  AccessibilityBridgeTestWindow* GetWindow() const { return gWindow_; }

 private:
  static AccessibilityBridgeTestWindow* gWindow_;
  FML_DISALLOW_COPY_AND_ASSIGN(AccessibilityBridgeMacWindowTest);
};

AccessibilityBridgeTestWindow* AccessibilityBridgeMacWindowTest::gWindow_ = nil;

// Test-specific name for AutoreleasePoolTest fixture.
using AccessibilityBridgeMacTest = AutoreleasePoolTest;

}  // namespace

TEST_F(AccessibilityBridgeMacWindowTest, SendsAccessibilityCreateNotificationFlutterViewWindow) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  NSWindow* expectedTarget = GetWindow();
  expectedTarget.contentView = viewController.view;

  // Setting up bridge so that the AccessibilityBridgeMacDelegateSpy
  // can query semantics information from.
  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  bridge->CommitUpdates();
  auto platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();

  // Creates a targeted event.
  ui::AXTree tree;
  ui::AXNode ax_node(&tree, nullptr, 0, 0);
  ui::AXNodeData node_data;
  node_data.id = 0;
  ax_node.SetData(node_data);
  std::vector<ui::AXEventIntent> intent;
  ui::AXEventGenerator::EventParams event_params(ui::AXEventGenerator::Event::CHILDREN_CHANGED,
                                                 ax::mojom::EventFrom::kNone, intent);
  ui::AXEventGenerator::TargetedEvent targeted_event(&ax_node, event_params);

  bridge->OnAccessibilityEvent(targeted_event);

  ASSERT_EQ(bridge->actual_notifications.count, 1u);
  id target = bridge->actual_notifications[NSAccessibilityCreatedNotification];
  ASSERT_NE(target, nil);
  EXPECT_EQ(target, expectedTarget);
  [engine shutDownEngine];
}

// Flutter used to assume that the accessibility root had ID 0.
// In a multi-view world, each view has its own accessibility root
// with a globally unique node ID.
//
//        node1
//          |
//        node2
TEST_F(AccessibilityBridgeMacWindowTest, NonZeroRootNodeId) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  NSWindow* expectedTarget = GetWindow();
  expectedTarget.contentView = viewController.view;

  // Setting up bridge so that the AccessibilityBridgeMacDelegateSpy
  // can query semantics information from.
  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());

  FlutterSemanticsNode2 node1 = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  std::vector<int32_t> node1_children{2};
  node1.id = 1;
  node1.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  node1.actions = static_cast<FlutterSemanticsAction>(0);
  node1.text_selection_base = -1;
  node1.text_selection_extent = -1;
  node1.label = "node1";
  node1.hint = "";
  node1.value = "";
  node1.increased_value = "";
  node1.decreased_value = "";
  node1.tooltip = "";
  node1.child_count = node1_children.size();
  node1.children_in_traversal_order = node1_children.data();
  node1.children_in_hit_test_order = node1_children.data();
  node1.custom_accessibility_actions_count = 0;
  node1.identifier = "";

  FlutterSemanticsNode2 node2 = {};
  node2.id = 2;
  node2.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  node2.actions = static_cast<FlutterSemanticsAction>(0);
  node2.text_selection_base = -1;
  node2.text_selection_extent = -1;
  node2.label = "node2";
  node2.hint = "";
  node2.value = "";
  node2.increased_value = "";
  node2.decreased_value = "";
  node2.tooltip = "";
  node2.child_count = 0;
  node2.custom_accessibility_actions_count = 0;
  node2.identifier = "";

  bridge->AddFlutterSemanticsNodeUpdate(node1);
  bridge->AddFlutterSemanticsNodeUpdate(node2);
  bridge->CommitUpdates();

  // Look up the root node delegate.
  auto root_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  ASSERT_TRUE(root_delegate);
  ASSERT_EQ(root_delegate->GetChildCount(), 1);

  // Look up the child node delegate.
  auto child_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(2).lock();
  ASSERT_TRUE(child_delegate);
  ASSERT_EQ(child_delegate->GetChildCount(), 0);

  // Ensure a node with ID 0 does not exist.
  auto invalid_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();
  ASSERT_FALSE(invalid_delegate);

  [engine shutDownEngine];
}

// A read-only or disabled text field is static text to macOS, with no
// FlutterTextField behind it. A new value used to be handed to one all the same,
// which ended the app (https://github.com/flutter/flutter/issues/196761).
TEST_F(AccessibilityBridgeMacWindowTest,
       ReadOnlyTextFieldValueChangeSendsValueChangedNotification) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  GetWindow().contentView = viewController.view;

  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());

  FlutterSemanticsFlags read_only = {.is_text_field = true, .is_read_only = true};
  FlutterSemanticsFlags disabled = {.is_enabled = FlutterTristate::kFlutterTristateFalse,
                                    .is_text_field = true};
  for (FlutterSemanticsFlags* flags : {&read_only, &disabled}) {
    FlutterSemanticsNode2 root = {};
    root.id = 0;
    root.flags2 = flags;
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    root.actions = static_cast<FlutterSemanticsAction>(0);
    root.text_selection_base = -1;
    root.text_selection_extent = -1;
    root.label = "Dimensions";
    root.hint = "";
    root.value = "8192 × 5464";
    root.increased_value = "";
    root.decreased_value = "";
    root.tooltip = "";
    root.child_count = 0;
    root.custom_accessibility_actions_count = 0;
    root.identifier = "";
    bridge->AddFlutterSemanticsNodeUpdate(root);
    bridge->CommitUpdates();

    id native_node =
        bridge->GetFlutterPlatformNodeDelegateFromID(0).lock()->GetNativeViewAccessible();
    ASSERT_TRUE([[native_node className] isEqualToString:@"AXPlatformNodeCocoa"]);

    [bridge->actual_notifications removeAllObjects];
    root.value = "9504 × 6336";
    bridge->AddFlutterSemanticsNodeUpdate(root);
    bridge->CommitUpdates();

    EXPECT_EQ(bridge->actual_notifications[NSAccessibilityValueChangedNotification], native_node);
    EXPECT_TRUE([[native_node accessibilityValue] isEqualToString:@"9504 × 6336"]);
  }
  [engine shutDownEngine];
}

TEST_F(AccessibilityBridgeMacTest, DoesNotSendAccessibilityCreateNotificationWhenHeadless) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;

  // Setting up bridge so that the AccessibilityBridgeMacDelegateSpy
  // can query semantics information from.
  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  bridge->CommitUpdates();
  auto platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();

  // Creates a targeted event.
  ui::AXTree tree;
  ui::AXNode ax_node(&tree, nullptr, 0, 0);
  ui::AXNodeData node_data;
  node_data.id = 0;
  ax_node.SetData(node_data);
  std::vector<ui::AXEventIntent> intent;
  ui::AXEventGenerator::EventParams event_params(ui::AXEventGenerator::Event::CHILDREN_CHANGED,
                                                 ax::mojom::EventFrom::kNone, intent);
  ui::AXEventGenerator::TargetedEvent targeted_event(&ax_node, event_params);

  bridge->OnAccessibilityEvent(targeted_event);

  // Does not send any notification if the engine is headless.
  EXPECT_EQ(bridge->actual_notifications.count, 0u);
  [engine shutDownEngine];
}

TEST_F(AccessibilityBridgeMacTest, DoesNotSendAccessibilityCreateNotificationWhenNoWindow) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;

  // Setting up bridge so that the AccessibilityBridgeMacDelegateSpy
  // can query semantics information from.
  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  bridge->CommitUpdates();
  auto platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();

  // Creates a targeted event.
  ui::AXTree tree;
  ui::AXNode ax_node(&tree, nullptr, 0, 0);
  ui::AXNodeData node_data;
  node_data.id = 0;
  ax_node.SetData(node_data);
  std::vector<ui::AXEventIntent> intent;
  ui::AXEventGenerator::EventParams event_params(ui::AXEventGenerator::Event::CHILDREN_CHANGED,
                                                 ax::mojom::EventFrom::kNone, intent);
  ui::AXEventGenerator::TargetedEvent targeted_event(&ax_node, event_params);

  bridge->OnAccessibilityEvent(targeted_event);

  // Does not send any notification if the flutter view is not attached to a NSWindow.
  EXPECT_EQ(bridge->actual_notifications.count, 0u);
  [engine shutDownEngine];
}

// A Flutter dialog is a group inside the Flutter view, so VoiceOver names only
// the view when focus moves into it. The bridge announces the dialog once per
// entry, as VoiceOver names a dialog window: "Add to Album, dialog".
//
//          root (0)
//         /        \
//   dialog (1)    outside (3)
//    /      \
// field (2) other (4)
TEST_F(AccessibilityBridgeMacWindowTest, AnnouncesDialogWhenFocusMovesIntoIt) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  NSWindow* expectedTarget = GetWindow();
  expectedTarget.contentView = viewController.view;

  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());

  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  auto add_node = [&bridge, &flags](int32_t id, const char* label, FlutterSemanticsRole role,
                                    size_t child_count, const int32_t* children) {
    FlutterSemanticsNode2 node = {};
    node.id = id;
    node.flags2 = &flags;
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    node.actions = static_cast<FlutterSemanticsAction>(0);
    node.text_selection_base = -1;
    node.text_selection_extent = -1;
    node.label = label;
    node.hint = "";
    node.value = "";
    node.increased_value = "";
    node.decreased_value = "";
    node.tooltip = "";
    node.child_count = child_count;
    node.children_in_traversal_order = children;
    node.custom_accessibility_actions_count = 0;
    node.identifier = "";
    node.rect = {0, 0, 100, 100};  // LTRB
    node.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    node.role = role;
    bridge->AddFlutterSemanticsNodeUpdate(node);
  };
  int32_t root_children[] = {1, 3};
  int32_t dialog_children[] = {2, 4};
  add_node(0, "", kFlutterSemanticsRoleNone, 2, root_children);
  add_node(1, "Add to Album", kFlutterSemanticsRoleDialog, 2, dialog_children);
  add_node(2, "Filter by album name", kFlutterSemanticsRoleNone, 0, nullptr);
  add_node(3, "Outside", kFlutterSemanticsRoleNone, 0, nullptr);
  add_node(4, "Cancel", kFlutterSemanticsRoleNone, 0, nullptr);
  bridge->CommitUpdates();

  auto focus = [&bridge](int32_t id) {
    ui::AXNode* ax_node = bridge->GetFlutterPlatformNodeDelegateFromID(id).lock()->GetAXNode();
    std::vector<ui::AXEventIntent> intent;
    ui::AXEventGenerator::EventParams event_params(ui::AXEventGenerator::Event::FOCUS_CHANGED,
                                                   ax::mojom::EventFrom::kNone, intent);
    bridge->OnAccessibilityEvent(ui::AXEventGenerator::TargetedEvent(ax_node, event_params));
  };
  NSString* expected = [NSString
      stringWithFormat:@"Add to Album, %@",
                       NSAccessibilityRoleDescription(NSAccessibilityWindowRole,
                                                      NSAccessibilityDialogSubrole)];

  // Focus moves into the dialog: it is named once.
  focus(2);
  ASSERT_EQ(bridge->actual_announcements.count, 1u);
  EXPECT_TRUE([bridge->actual_announcements[0] isEqualToString:expected]);

  // Focus moves within the dialog, then out of it: nothing more is said.
  focus(4);
  focus(3);
  EXPECT_EQ(bridge->actual_announcements.count, 1u);

  // Focus comes back into the dialog: it is named again.
  focus(2);
  ASSERT_EQ(bridge->actual_announcements.count, 2u);
  EXPECT_TRUE([bridge->actual_announcements[1] isEqualToString:expected]);

  [engine shutDownEngine];
}

// The controls in a Flutter view are not AppKit responders, so the bridge tells
// macOS when keyboard focus moves to one, and the view answers with that
// control when it is asked for the focused element. Before, macOS went on
// reporting the whole view as focused.
//
//                  root (0)
//          /       |        |         \
//  button (1)  row (2)  group (3)  text field (5)
//                           |
//                   nothing to say (4)
TEST_F(AccessibilityBridgeMacWindowTest, ReportsTheControlWithKeyboardFocus) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  AccessibilityBridgeTestWindow* window = GetWindow();
  window.contentView = viewController.view;
  window.testKeyWindow = YES;

  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());

  // Sends the tree with keyboard focus on the given node.
  auto update = [&bridge](int32_t focused_id) {
    int32_t root_children[] = {1, 2, 3, 5};
    int32_t group_children[] = {4};
    const char* labels[] = {"root", "Clear search", "GPS Logger", "Group", "", "Search"};
    FlutterSemanticsFlags flags[6] = {};
    for (int32_t id = 0; id < 6; id++) {
      flags[id].is_button = id == 1;
      flags[id].is_text_field = id == 5;
      flags[id].is_focused = id == focused_id ? FlutterTristate::kFlutterTristateTrue
                                              : FlutterTristate::kFlutterTristateFalse;
      FlutterSemanticsNode2 node = {};
      node.id = id;
      node.flags2 = &flags[id];
      // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
      node.actions = static_cast<FlutterSemanticsAction>(0);
      node.text_selection_base = -1;
      node.text_selection_extent = -1;
      node.label = labels[id];
      node.hint = "";
      node.value = "";
      node.increased_value = "";
      node.decreased_value = "";
      node.tooltip = "";
      node.child_count = id == 0 ? 4 : (id == 3 ? 1 : 0);
      node.children_in_traversal_order =
          id == 0 ? root_children : (id == 3 ? group_children : nullptr);
      node.custom_accessibility_actions_count = 0;
      node.identifier = "";
      node.rect = {0, 0, 100, 100};  // LTRB
      node.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
      bridge->AddFlutterSemanticsNodeUpdate(node);
    }
    [bridge->actual_notifications removeAllObjects];
    bridge->CommitUpdates();
  };
  auto element = [&bridge](int32_t node_id) -> id {
    return bridge->GetFlutterPlatformNodeDelegateFromID(node_id).lock()->GetNativeViewAccessible();
  };
  auto notified = [&bridge]() -> id {
    return bridge->actual_notifications[NSAccessibilityFocusedUIElementChangedNotification];
  };
  FlutterView* view = viewController.flutterView;

  // Nothing in the view has focus, so the view itself is the answer.
  update(-1);
  EXPECT_EQ(notified(), nil);
  EXPECT_EQ([view accessibilityFocusedUIElement], view);

  // Tab to the button, then to the row, which is plain text to macOS.
  update(1);
  EXPECT_EQ(notified(), element(1));
  EXPECT_EQ([view accessibilityFocusedUIElement], element(1));
  EXPECT_TRUE([element(1) isAccessibilityFocused]);
  EXPECT_FALSE([element(2) isAccessibilityFocused]);

  update(2);
  EXPECT_EQ(notified(), element(2));
  EXPECT_EQ([view accessibilityFocusedUIElement], element(2));
  EXPECT_FALSE([element(1) isAccessibilityFocused]);
  EXPECT_TRUE([element(2) isAccessibilityFocused]);

  // macOS never sees a node without any text, so its group is reported.
  update(4);
  EXPECT_EQ(notified(), element(3));
  EXPECT_EQ([view accessibilityFocusedUIElement], element(3));

  // The native view of a text field is ignored, its cell is the element. Coming
  // back to the field is news each time, also where AppKit says nothing.
  id field = ((NSTextField*)element(5)).cell;
  for (int i = 0; i < 2; i++) {
    update(5);
    EXPECT_EQ(notified(), field);
    EXPECT_EQ([view accessibilityFocusedUIElement], field);

    update(1);
    EXPECT_EQ(notified(), element(1));
    EXPECT_EQ([view accessibilityFocusedUIElement], element(1));
  }

  // Focus that moves in a window that isn't the key window is no news, but the
  // view knows it for when its window becomes key.
  window.testKeyWindow = NO;
  update(2);
  EXPECT_EQ(notified(), nil);
  EXPECT_EQ([view accessibilityFocusedUIElement], element(2));

  [engine shutDownEngine];
}

// Escape in a search box clears it and takes focus away from it, in one update.
// The new value must not make the field first responder again: it would then
// take every key, and Flutter, which has stopped editing it, would get none.
TEST_F(AccessibilityBridgeMacWindowTest, TextFieldThatLostFocusLeavesTheKeyboardAlone) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  AccessibilityBridgeTestWindow* window = GetWindow();
  window.contentView = viewController.view;

  engine.semanticsEnabled = YES;
  auto bridge = std::static_pointer_cast<AccessibilityBridgeMacSpy>(
      viewController.accessibilityBridge.lock());

  auto update = [&bridge](const char* value, bool focused) {
    int32_t root_children[] = {1};
    FlutterSemanticsFlags flags[2] = {};
    for (int32_t id = 0; id < 2; id++) {
      flags[id].is_text_field = id == 1;
      flags[id].is_focused = id == 1 && focused ? FlutterTristate::kFlutterTristateTrue
                                                : FlutterTristate::kFlutterTristateFalse;
      FlutterSemanticsNode2 node = {};
      node.id = id;
      node.flags2 = &flags[id];
      // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
      node.actions = static_cast<FlutterSemanticsAction>(0);
      node.text_selection_base = -1;
      node.text_selection_extent = -1;
      node.label = id == 0 ? "root" : "Search";
      node.hint = "";
      node.value = id == 0 ? "" : value;
      node.increased_value = "";
      node.decreased_value = "";
      node.tooltip = "";
      node.child_count = id == 0 ? 1 : 0;
      node.children_in_traversal_order = id == 0 ? root_children : nullptr;
      node.custom_accessibility_actions_count = 0;
      node.identifier = "";
      node.rect = {0, 0, 100, 100};  // LTRB
      node.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
      bridge->AddFlutterSemanticsNodeUpdate(node);
    }
    bridge->CommitUpdates();
  };
  FlutterView* view = viewController.flutterView;

  update("home", true);
  NSTextField* field = (NSTextField*)bridge->GetFlutterPlatformNodeDelegateFromID(1)
                           .lock()
                           ->GetNativeViewAccessible();
  EXPECT_NE(field.currentEditor, nil);
  EXPECT_TRUE([field.accessibilityValue isEqualToString:@"home"]);

  // Flutter stops editing the field, then the update with the new value comes.
  [window makeFirstResponder:view];
  EXPECT_EQ(field.currentEditor, nil);
  update("", false);
  EXPECT_EQ(field.currentEditor, nil);
  EXPECT_EQ(window.firstResponder, view);
  // macOS reads the new value, not the text from when the field was edited.
  EXPECT_TRUE([field.accessibilityValue isEqualToString:@""]);

  // The app can fill the field again while the keyboard is elsewhere.
  update("work", false);
  EXPECT_EQ(field.currentEditor, nil);
  EXPECT_TRUE([field.accessibilityValue isEqualToString:@"work"]);

  [engine shutDownEngine];
}

}  // namespace flutter::testing
