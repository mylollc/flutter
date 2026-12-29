// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include "flutter/testing/testing.h"

#import "flutter/shell/platform/darwin/macos/framework/Headers/FlutterAppDelegate.h"
#import "flutter/shell/platform/darwin/macos/framework/Headers/FlutterEngine.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/AccessibilityBridgeMac.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterDartProject_Internal.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterEngine_Internal.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterPlatformNodeDelegateMac.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterTextInputPlugin.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterTextInputSemanticsObject.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterViewControllerTestUtils.h"
#import "flutter/shell/platform/darwin/macos/framework/Source/FlutterViewController_Internal.h"

#include "flutter/shell/platform/common/accessibility_bridge.h"
#include "flutter/shell/platform/embedder/test_utils/proc_table_replacement.h"
#include "flutter/third_party/accessibility/ax/ax_action_data.h"

namespace flutter::testing {

namespace {
// Returns a view controller configured for the text fixture resource configuration.
FlutterViewController* CreateTestViewController() {
  NSString* fixtures = @(testing::GetFixturesPath());
  FlutterDartProject* project = [[FlutterDartProject alloc]
      initWithAssetsPath:fixtures
             ICUDataPath:[fixtures stringByAppendingString:@"/icudtl.dat"]];
  return [[FlutterViewController alloc] initWithProject:project];
}
}  // namespace

TEST(FlutterPlatformNodeDelegateMac, Basics) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.label = "accessibility";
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

  auto root_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();
  // Verify the accessibility attribute matches.
  NSAccessibilityElement* native_accessibility =
      root_platform_node_delegate->GetNativeViewAccessible();
  ASSERT_NE(native_accessibility, nil);
  EXPECT_TRUE([native_accessibility.accessibilityValue isEqualToString:@"accessibility"]);
  EXPECT_TRUE(
      [native_accessibility.accessibilityRole isEqualToString:NSAccessibilityStaticTextRole]);
  EXPECT_EQ([native_accessibility.accessibilityChildren count], 0u);
  [engine shutDownEngine];
}

TEST(FlutterPlatformNodeDelegateMac, SelectableTextHasCorrectSemantics) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{.is_text_field = true, .is_read_only = true};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = 1;
  root.text_selection_extent = 3;
  root.label = "";
  root.hint = "";
  // Selectable text store its text in value
  root.value = "selectable text";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  bridge->CommitUpdates();

  auto root_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();
  // Verify the accessibility attribute matches.
  NSAccessibilityElement* native_accessibility =
      root_platform_node_delegate->GetNativeViewAccessible();
  ASSERT_NE(native_accessibility, nil);
  EXPECT_TRUE([native_accessibility.accessibilityValue isEqualToString:@"selectable text"]);
  EXPECT_TRUE(
      [native_accessibility.accessibilityRole isEqualToString:NSAccessibilityStaticTextRole]);
  EXPECT_EQ([native_accessibility.accessibilityChildren count], 0u);
  NSRange selection = native_accessibility.accessibilitySelectedTextRange;
  EXPECT_EQ(selection.location, 1u);
  EXPECT_EQ(selection.length, 2u);
  EXPECT_TRUE([native_accessibility.accessibilitySelectedText isEqualToString:@"el"]);
}

TEST(FlutterPlatformNodeDelegateMac, SelectableTextWithoutSelectionReturnZeroRange) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{.is_text_field = true, .is_read_only = true};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.label = "";
  root.hint = "";
  // Selectable text store its text in value
  root.value = "selectable text";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  bridge->CommitUpdates();

  auto root_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();
  // Verify the accessibility attribute matches.
  NSAccessibilityElement* native_accessibility =
      root_platform_node_delegate->GetNativeViewAccessible();
  ASSERT_NE(native_accessibility, nil);
  NSRange selection = native_accessibility.accessibilitySelectedTextRange;
  EXPECT_TRUE(selection.location == NSNotFound);
  EXPECT_EQ(selection.length, 0u);
}

// A read-only text field with a label ("Dimensions") and a value is static text
// to macOS. The value is its text, and the label its name. macOS used to get the
// label as the text and the value nowhere.
TEST(FlutterPlatformNodeDelegateMac, ReadOnlyTextFieldHasItsNameAndItsValue) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{.is_text_field = true, .is_read_only = true};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  // The end of the value, which is longer than the label.
  root.text_selection_base = 7;
  root.text_selection_extent = 11;
  root.label = "Dimensions";
  root.hint = "";
  root.value = "8192 x 5464";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 0;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);
  bridge->CommitUpdates();

  NSAccessibilityElement* native_accessibility =
      bridge->GetFlutterPlatformNodeDelegateFromID(0).lock()->GetNativeViewAccessible();
  ASSERT_NE(native_accessibility, nil);
  EXPECT_TRUE(
      [native_accessibility.accessibilityRole isEqualToString:NSAccessibilityStaticTextRole]);
  EXPECT_TRUE([native_accessibility.accessibilityValue isEqualToString:@"8192 x 5464"]);
  EXPECT_TRUE([native_accessibility.accessibilityLabel isEqualToString:@"Dimensions"]);
  // VoiceOver reads the label and the title, so the name is in one of them only.
  EXPECT_EQ(native_accessibility.accessibilityTitle.length, 0u);
  EXPECT_TRUE([native_accessibility.accessibilitySelectedText isEqualToString:@"5464"]);

  // Without a value the label is the text, as for any other text.
  root.text_selection_base = -1;
  root.text_selection_extent = -1;
  root.value = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);
  bridge->CommitUpdates();
  EXPECT_TRUE([native_accessibility.accessibilityValue isEqualToString:@"Dimensions"]);
  EXPECT_EQ(native_accessibility.accessibilityLabel.length, 0u);

  [engine shutDownEngine];
}

// MOCK_ENGINE_PROC is leaky by design
// NOLINTBEGIN(clang-analyzer-core.StackAddressEscape)

TEST(FlutterPlatformNodeDelegateMac, CanPerformAction) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;

  // Attach the view to a NSWindow.
  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;

  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{};
  root.flags2 = &flags;
  root.id = 0;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t children[] = {1};
  root.children_in_traversal_order = children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(root);

  FlutterSemanticsNode2 child1 = {};
  FlutterSemanticsFlags child_flags = FlutterSemanticsFlags{};
  child1.flags2 = &child_flags;
  child1.id = 1;
  child1.label = "child 1";
  child1.hint = "";
  child1.value = "";
  child1.increased_value = "";
  child1.decreased_value = "";
  child1.tooltip = "";
  child1.child_count = 0;
  child1.custom_accessibility_actions_count = 0;
  child1.identifier = "";
  bridge->AddFlutterSemanticsNodeUpdate(child1);

  bridge->CommitUpdates();

  auto root_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();

  // Set up embedder API mock.
  FlutterSemanticsAction called_action;
  uint64_t called_id;

  engine.embedderAPI.DispatchSemanticsAction = MOCK_ENGINE_PROC(
      DispatchSemanticsAction,
      ([&called_id, &called_action](auto engine, uint64_t id, FlutterSemanticsAction action,
                                    const uint8_t* data, size_t data_length) {
        called_id = id;
        called_action = action;
        return kSuccess;
      }));

  // Performs an AXAction.
  ui::AXActionData action_data;
  action_data.action = ax::mojom::Action::kDoDefault;
  root_platform_node_delegate->AccessibilityPerformAction(action_data);

  EXPECT_EQ(called_action, FlutterSemanticsAction::kFlutterSemanticsActionTap);
  EXPECT_EQ(called_id, 1u);

  [engine setViewController:nil];
  [engine shutDownEngine];
}

// NOLINTEND(clang-analyzer-core.StackAddressEscape)

TEST(FlutterPlatformNodeDelegateMac, TextFieldUsesFlutterTextField) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  // Unit test localization is unnecessary.
  // NOLINTNEXTLINE(clang-analyzer-optin.osx.cocoa.localizability.NonLocalizedStringChecker)
  engine.textInputPlugin.string = @"textfield";
  // Creates a NSWindow so that the native text field can become first responder.
  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  FlutterSemanticsFlags child_flags = FlutterSemanticsFlags{.is_text_field = true};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t children[] = {1};
  root.children_in_traversal_order = children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 100, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  double rectSize = 50;
  double transformFactor = 0.5;

  FlutterSemanticsNode2 child1 = {};
  child1.id = 1;
  child1.flags2 = &child_flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  child1.actions = static_cast<FlutterSemanticsAction>(0);
  child1.label = "";
  child1.hint = "";
  child1.value = "textfield";
  child1.increased_value = "";
  child1.decreased_value = "";
  child1.tooltip = "";
  child1.text_selection_base = -1;
  child1.text_selection_extent = -1;
  child1.child_count = 0;
  child1.custom_accessibility_actions_count = 0;
  child1.identifier = "";
  child1.rect = {0, 0, rectSize, rectSize};  // LTRB
  child1.transform = {transformFactor, 0, 0, 0, transformFactor, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(child1);

  bridge->CommitUpdates();

  auto child_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  // Verify the accessibility attribute matches.
  id native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  EXPECT_EQ([native_accessibility isKindOfClass:[FlutterTextField class]], YES);
  FlutterTextField* native_text_field = (FlutterTextField*)native_accessibility;

  NSView* view = viewController.flutterView;
  CGRect scaledBounds = [view convertRectToBacking:view.bounds];
  CGSize scaledSize = scaledBounds.size;
  double pixelRatio = view.bounds.size.width == 0 ? 1 : scaledSize.width / view.bounds.size.width;

  double expectedFrameSize = rectSize * transformFactor / pixelRatio;
  EXPECT_EQ(NSEqualRects(native_text_field.frame, NSMakeRect(0, 600 - expectedFrameSize,
                                                             expectedFrameSize, expectedFrameSize)),
            YES);

  [native_text_field startEditing];
  EXPECT_EQ([native_text_field.stringValue isEqualToString:@"textfield"], YES);
}

// Keyboard focus reaching a text field (a click, Tab) makes the field the
// field editor's client, as VoiceOver focusing it does. Before, the field
// editor stayed first responder on its own, outside the field, and was the
// focused accessibility element: an unnamed text area whose parent was the
// window, so VoiceOver's next move left the window's content.
TEST(FlutterPlatformNodeDelegateMac, KeyboardFocusOnTextFieldStartsEditing) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  // Creates a NSWindow so that the native text field can become first responder.
  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  FlutterSemanticsFlags child_flags = FlutterSemanticsFlags{
      .is_focused = FlutterTristate::kFlutterTristateTrue, .is_text_field = true};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t children[] = {1};
  root.children_in_traversal_order = children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 100, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  FlutterSemanticsNode2 child1 = {};
  child1.id = 1;
  child1.flags2 = &child_flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  child1.actions = static_cast<FlutterSemanticsAction>(0);
  child1.label = "Search";
  child1.hint = "";
  child1.value = "";
  child1.increased_value = "";
  child1.decreased_value = "";
  child1.tooltip = "";
  child1.text_selection_base = -1;
  child1.text_selection_extent = -1;
  child1.child_count = 0;
  child1.custom_accessibility_actions_count = 0;
  child1.identifier = "";
  child1.rect = {0, 0, 50, 50};  // LTRB
  child1.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(child1);

  bridge->CommitUpdates();

  auto root_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock();
  auto child_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  id native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  ASSERT_TRUE([native_accessibility isKindOfClass:[FlutterTextField class]]);
  FlutterTextField* native_text_field = (FlutterTextField*)native_accessibility;

  EXPECT_EQ(engine.textInputPlugin.client, native_text_field);
  // The field sits in the tree: its parent is the root's element, which
  // lists it among its children.
  EXPECT_EQ([native_text_field accessibilityParent],
            root_platform_node_delegate-> GetNativeViewAccessible());
  [engine shutDownEngine];
}

// A control inside a text field (a clear button) is a child of the field's
// semantics node. AppKit shows the FlutterTextField's cell in the accessibility
// tree in place of the view, so the cell lists the control among its children
// and finds it in a hit test, and the control names the cell as its parent.
// Before, the field reported no children and VoiceOver could not reach the
// button.
TEST(FlutterPlatformNodeDelegateMac, TextFieldListsTheControlInsideIt) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  FlutterSemanticsFlags root_flags = FlutterSemanticsFlags{};
  FlutterSemanticsFlags field_flags = FlutterSemanticsFlags{.is_text_field = true};
  FlutterSemanticsFlags button_flags = FlutterSemanticsFlags{.is_button = true};

  FlutterSemanticsNode2 root = {};
  root.id = 0;
  root.flags2 = &root_flags;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t root_children[] = {1};
  root.children_in_traversal_order = root_children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 200, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  FlutterSemanticsNode2 field = {};
  field.id = 1;
  field.flags2 = &field_flags;
  field.label = "Title";
  field.hint = "";
  field.value = "Opera House";
  field.increased_value = "";
  field.decreased_value = "";
  field.tooltip = "";
  field.text_selection_base = -1;
  field.text_selection_extent = -1;
  field.child_count = 1;
  int32_t field_children[] = {2};
  field.children_in_traversal_order = field_children;
  field.custom_accessibility_actions_count = 0;
  field.identifier = "";
  field.rect = {0, 0, 200, 40};  // LTRB
  field.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(field);

  FlutterSemanticsNode2 button = {};
  button.id = 2;
  button.flags2 = &button_flags;
  button.actions = kFlutterSemanticsActionTap;
  button.label = "Clear Title";
  button.hint = "";
  button.value = "";
  button.increased_value = "";
  button.decreased_value = "";
  button.tooltip = "";
  button.text_selection_base = -1;
  button.text_selection_extent = -1;
  button.child_count = 0;
  button.custom_accessibility_actions_count = 0;
  button.identifier = "";
  button.rect = {0, 0, 40, 40};  // LTRB
  button.transform = {1, 0, 160, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(button);

  bridge->CommitUpdates();

  auto field_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  auto button_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(2).lock();
  id native_field = field_delegate->GetNativeViewAccessible();
  id native_button = button_delegate->GetNativeViewAccessible();
  ASSERT_TRUE([native_field isKindOfClass:[FlutterTextField class]]);

  // The root's element lists the field once, as its cell.
  id field_element = ((FlutterTextField*)native_field).cell;
  id native_root =
      bridge->GetFlutterPlatformNodeDelegateFromID(0).lock()->GetNativeViewAccessible();
  EXPECT_TRUE([[native_root accessibilityChildren] isEqualToArray:@[ field_element ]]);

  EXPECT_TRUE([[field_element accessibilityChildren] isEqualToArray:@[ native_button ]]);
  EXPECT_TRUE([[native_button accessibilityRole] isEqualToString:NSAccessibilityButtonRole]);
  EXPECT_TRUE([[native_button accessibilityLabel] isEqualToString:@"Clear Title"]);
  EXPECT_EQ([native_button accessibilityParent], field_element);

  NSRect button_frame = [native_button accessibilityFrame];
  EXPECT_FALSE(NSIsEmptyRect(button_frame));
  NSPoint on_button = NSMakePoint(NSMidX(button_frame), NSMidY(button_frame));
  EXPECT_EQ([field_element accessibilityHitTest:on_button], native_button);

  [engine shutDownEngine];
}

// Every element names the window that shows its view as its window, for a
// native text field as well as for an ordinary control. Before, all of them
// named the app delegate's main window, whichever window they were in.
TEST(FlutterPlatformNodeDelegateMac, ElementsNameTheWindowOfTheirView) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  // The app's main window is another one.
  NSWindow* main_window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                      styleMask:NSBorderlessWindowMask
                                                        backing:NSBackingStoreBuffered
                                                          defer:NO];
  FlutterAppDelegate* app_delegate = [[FlutterAppDelegate alloc] init];
  app_delegate.mainFlutterWindow = main_window;
  id<NSApplicationDelegate> previous_delegate = [NSApplication sharedApplication].delegate;
  [NSApplication sharedApplication].delegate = app_delegate;

  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  FlutterSemanticsFlags root_flags = FlutterSemanticsFlags{};
  FlutterSemanticsFlags field_flags = FlutterSemanticsFlags{.is_text_field = true};
  FlutterSemanticsFlags button_flags = FlutterSemanticsFlags{.is_button = true};

  FlutterSemanticsNode2 root = {};
  root.id = 0;
  root.flags2 = &root_flags;
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 2;
  int32_t root_children[] = {1, 2};
  root.children_in_traversal_order = root_children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 200, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  FlutterSemanticsNode2 field = {};
  field.id = 1;
  field.flags2 = &field_flags;
  field.label = "Search keywords";
  field.hint = "";
  field.value = "";
  field.increased_value = "";
  field.decreased_value = "";
  field.tooltip = "";
  field.text_selection_base = -1;
  field.text_selection_extent = -1;
  field.child_count = 0;
  field.custom_accessibility_actions_count = 0;
  field.identifier = "";
  field.rect = {0, 0, 100, 40};  // LTRB
  field.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(field);

  FlutterSemanticsNode2 button = {};
  button.id = 2;
  button.flags2 = &button_flags;
  button.actions = kFlutterSemanticsActionTap;
  button.label = "Add Keyword";
  button.hint = "";
  button.value = "";
  button.increased_value = "";
  button.decreased_value = "";
  button.tooltip = "";
  button.text_selection_base = -1;
  button.text_selection_extent = -1;
  button.child_count = 0;
  button.custom_accessibility_actions_count = 0;
  button.identifier = "";
  button.rect = {0, 0, 40, 40};  // LTRB
  button.transform = {1, 0, 160, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(button);

  bridge->CommitUpdates();

  id native_root =
      bridge->GetFlutterPlatformNodeDelegateFromID(0).lock()->GetNativeViewAccessible();
  id native_field =
      bridge->GetFlutterPlatformNodeDelegateFromID(1).lock()->GetNativeViewAccessible();
  id native_button =
      bridge->GetFlutterPlatformNodeDelegateFromID(2).lock()->GetNativeViewAccessible();
  ASSERT_TRUE([native_field isKindOfClass:[FlutterTextField class]]);

  id field_element = ((FlutterTextField*)native_field).cell;
  for (id element in @[ native_root, field_element, native_button ]) {
    EXPECT_EQ([element accessibilityWindow], window);
    EXPECT_EQ([element accessibilityTopLevelUIElement], window);
  }

  // A view that has left its window names none, not the main one.
  window.contentView = nil;
  EXPECT_EQ([native_button accessibilityWindow], nil);

  [NSApplication sharedApplication].delegate = previous_delegate;
  [engine shutDownEngine];
}

// A disabled (but otherwise editable) text field must be exposed as static text
// rather than a `FlutterTextField`. This exercises the `!IsReadOnlyOrDisabled()`
// guard in `Init`: the `GetData()` override rewrites the role to `kStaticText`,
// but the node retains its `kEditableRoot` attribute, so `GetData().IsTextField()`
// still returns true. The restriction check is what keeps a disabled field from
// being instantiated as an editable `FlutterTextField`.
TEST(FlutterPlatformNodeDelegateMac, DisabledTextFieldDoesNotUseFlutterTextField) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  // Creates a NSWindow so that the native accessibility element has a hosting view.
  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  // A text field that is editable (not read-only) but disabled.
  FlutterSemanticsFlags child_flags =
      FlutterSemanticsFlags{.is_enabled = FlutterTristate::kFlutterTristateFalse,
                            .is_text_field = true,
                            .is_read_only = false};
  root.id = 0;
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t children[] = {1};
  root.children_in_traversal_order = children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 100, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  FlutterSemanticsNode2 child1 = {};
  child1.id = 1;
  child1.flags2 = &child_flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  child1.actions = static_cast<FlutterSemanticsAction>(0);
  child1.label = "";
  child1.hint = "";
  child1.value = "disabled textfield";
  child1.increased_value = "";
  child1.decreased_value = "";
  child1.tooltip = "";
  child1.text_selection_base = -1;
  child1.text_selection_extent = -1;
  child1.child_count = 0;
  child1.custom_accessibility_actions_count = 0;
  child1.identifier = "";
  child1.rect = {0, 0, 50, 50};  // LTRB
  child1.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(child1);

  bridge->CommitUpdates();

  auto child_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  // The disabled text field must not be backed by a `FlutterTextField`.
  id native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  EXPECT_FALSE([native_accessibility isKindOfClass:[FlutterTextField class]]);
  EXPECT_TRUE(
      [[native_accessibility accessibilityRole] isEqualToString:NSAccessibilityStaticTextRole]);

  [engine shutDownEngine];
}

TEST(FlutterPlatformNodeDelegateMac, ChangingFlagsUpdatesNativeViewAccessible) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];

  // Creates a NSWindow so that the native text field can become first responder.
  NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
                                                 styleMask:NSBorderlessWindowMask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.contentView = viewController.view;
  engine.semanticsEnabled = YES;

  auto bridge = viewController.accessibilityBridge.lock();
  // Initialize ax node data.
  FlutterSemanticsNode2 root = {};
  root.id = 0;
  FlutterSemanticsFlags flags = FlutterSemanticsFlags{0};
  root.flags2 = &flags;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  root.actions = static_cast<FlutterSemanticsAction>(0);
  root.label = "root";
  root.hint = "";
  root.value = "";
  root.increased_value = "";
  root.decreased_value = "";
  root.tooltip = "";
  root.child_count = 1;
  int32_t children[] = {1};
  root.children_in_traversal_order = children;
  root.custom_accessibility_actions_count = 0;
  root.identifier = "";
  root.rect = {0, 0, 100, 100};  // LTRB
  root.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(root);

  double rectSize = 50;
  double transformFactor = 0.5;

  FlutterSemanticsNode2 child1 = {};
  FlutterSemanticsFlags child_flags = FlutterSemanticsFlags{0};
  child1.flags2 = &child_flags;
  child1.id = 1;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  child1.actions = static_cast<FlutterSemanticsAction>(0);
  child1.label = "";
  child1.hint = "";
  child1.value = "textfield";
  child1.increased_value = "";
  child1.decreased_value = "";
  child1.tooltip = "";
  child1.text_selection_base = -1;
  child1.text_selection_extent = -1;
  child1.child_count = 0;
  child1.custom_accessibility_actions_count = 0;
  child1.identifier = "";
  child1.rect = {0, 0, rectSize, rectSize};  // LTRB
  child1.transform = {transformFactor, 0, 0, 0, transformFactor, 0, 0, 0, 1};
  bridge->AddFlutterSemanticsNodeUpdate(child1);

  bridge->CommitUpdates();

  auto child_platform_node_delegate = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock();
  // Verify the accessibility attribute matches.
  id native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  EXPECT_TRUE([[native_accessibility className] isEqualToString:@"AXPlatformNodeCocoa"]);

  // Converting child to text field should produce `FlutterTextField` native view accessible.

  FlutterSemanticsFlags child_flags_updated_1 = FlutterSemanticsFlags{.is_text_field = true};
  child1.flags2 = &child_flags_updated_1;
  bridge->AddFlutterSemanticsNodeUpdate(child1);
  bridge->CommitUpdates();

  native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  EXPECT_TRUE([native_accessibility isKindOfClass:[FlutterTextField class]]);

  FlutterSemanticsFlags child_flags_updated_2 = FlutterSemanticsFlags{.is_text_field = false};
  child1.flags2 = &child_flags_updated_2;
  bridge->AddFlutterSemanticsNodeUpdate(child1);
  bridge->CommitUpdates();

  native_accessibility = child_platform_node_delegate->GetNativeViewAccessible();
  EXPECT_TRUE([[native_accessibility className] isEqualToString:@"AXPlatformNodeCocoa"]);
}

// A control that is off (hasEnabledState without isEnabled) reaches macOS as
// not enabled (AXEnabled = NO), so VoiceOver reads it as "dimmed". Before the
// accessibility bridge set the node's restriction, every Flutter button and
// checkbox on the Mac reported AXEnabled = YES, whatever the app said.
// AppKit reads an element only through the selectors that
// isAccessibilitySelectorAllowed: allows, so a disabled control must still
// allow its getters (its role, name and enabled state), and refuse only its
// setters and actions.
TEST(FlutterPlatformNodeDelegateMac, DisabledControlsAreNotAccessibilityEnabled) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();

  FlutterSemanticsFlags root_flags = FlutterSemanticsFlags{};
  FlutterSemanticsFlags disabled_button_flags = FlutterSemanticsFlags{
      .is_enabled = FlutterTristate::kFlutterTristateFalse, .is_button = true};
  FlutterSemanticsFlags enabled_button_flags =
      FlutterSemanticsFlags{.is_enabled = FlutterTristate::kFlutterTristateTrue, .is_button = true};
  FlutterSemanticsFlags disabled_checkbox_flags =
      FlutterSemanticsFlags{.is_checked = FlutterCheckState::kFlutterCheckStateTrue,
                            .is_enabled = FlutterTristate::kFlutterTristateFalse};

  auto add_node = [&bridge](int32_t id, const char* label, FlutterSemanticsFlags* flags,
                            FlutterSemanticsAction actions, size_t child_count,
                            const int32_t* children) {
    FlutterSemanticsNode2 node = {};
    node.id = id;
    node.flags2 = flags;
    node.actions = actions;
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
    bridge->AddFlutterSemanticsNodeUpdate(node);
  };
  int32_t children[] = {1, 2, 3};
  // NOLINTBEGIN(clang-analyzer-optin.core.EnumCastOutOfRange)
  add_node(0, "root", &root_flags, static_cast<FlutterSemanticsAction>(0), 3, children);
  add_node(1, "Ignore untagged faces", &disabled_button_flags,
           static_cast<FlutterSemanticsAction>(0), 0, nullptr);
  add_node(2, "Rescan faces", &enabled_button_flags,
           FlutterSemanticsAction::kFlutterSemanticsActionTap, 0, nullptr);
  add_node(3, "Info", &disabled_checkbox_flags, static_cast<FlutterSemanticsAction>(0), 0, nullptr);
  // NOLINTEND(clang-analyzer-optin.core.EnumCastOutOfRange)
  bridge->CommitUpdates();

  id disabled_button =
      bridge->GetFlutterPlatformNodeDelegateFromID(1).lock()->GetNativeViewAccessible();
  ASSERT_NE(disabled_button, nil);
  EXPECT_TRUE([[disabled_button accessibilityRole] isEqualToString:NSAccessibilityButtonRole]);
  EXPECT_FALSE([disabled_button isAccessibilityEnabled]);
  EXPECT_TRUE([disabled_button isAccessibilitySelectorAllowed:@selector(accessibilityRole)]);
  EXPECT_TRUE([disabled_button isAccessibilitySelectorAllowed:@selector(accessibilityLabel)]);
  EXPECT_TRUE([disabled_button isAccessibilitySelectorAllowed:@selector(isAccessibilityEnabled)]);
  EXPECT_FALSE(
      [disabled_button isAccessibilitySelectorAllowed:@selector(accessibilityPerformPress)]);
  EXPECT_FALSE(
      [disabled_button isAccessibilitySelectorAllowed:@selector(setAccessibilityFocused:)]);
  EXPECT_FALSE([disabled_button isAccessibilitySelectorAllowed:@selector(setAccessibilityValue:)]);

  id enabled_button =
      bridge->GetFlutterPlatformNodeDelegateFromID(2).lock()->GetNativeViewAccessible();
  ASSERT_NE(enabled_button, nil);
  EXPECT_TRUE([[enabled_button accessibilityRole] isEqualToString:NSAccessibilityButtonRole]);
  EXPECT_TRUE([enabled_button isAccessibilityEnabled]);

  id disabled_checkbox =
      bridge->GetFlutterPlatformNodeDelegateFromID(3).lock()->GetNativeViewAccessible();
  ASSERT_NE(disabled_checkbox, nil);
  EXPECT_TRUE([[disabled_checkbox accessibilityRole] isEqualToString:NSAccessibilityCheckBoxRole]);
  EXPECT_FALSE([disabled_checkbox isAccessibilityEnabled]);
  EXPECT_TRUE([disabled_checkbox isAccessibilitySelectorAllowed:@selector(accessibilityValue)]);

  [engine shutDownEngine];
}

TEST(FlutterPlatformNodeDelegateMac, DialogIsNamedAndDescribedAsADialog) {
  FlutterViewController* viewController = CreateTestViewController();
  FlutterEngine* engine = viewController.engine;
  [viewController loadView];
  engine.semanticsEnabled = YES;
  auto bridge = viewController.accessibilityBridge.lock();

  FlutterSemanticsFlags root_flags = FlutterSemanticsFlags{};
  FlutterSemanticsFlags dialog_flags = FlutterSemanticsFlags{};
  FlutterSemanticsFlags text_flags = FlutterSemanticsFlags{};
  auto add_node = [&bridge](int32_t id, const char* label, FlutterSemanticsFlags* flags,
                            FlutterSemanticsRole role, size_t child_count,
                            const int32_t* children) {
    FlutterSemanticsNode2 node = {};
    node.id = id;
    node.flags2 = flags;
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
  int32_t root_children[] = {1};
  int32_t dialog_children[] = {2};
  add_node(0, "", &root_flags, kFlutterSemanticsRoleNone, 1, root_children);
  add_node(1, "Add to Album", &dialog_flags, kFlutterSemanticsRoleDialog, 1, dialog_children);
  add_node(2, "Albums", &text_flags, kFlutterSemanticsRoleNone, 0, nullptr);
  bridge->CommitUpdates();

  // VoiceOver reads the name and the role description: "Add to Album, dialog".
  id dialog = bridge->GetFlutterPlatformNodeDelegateFromID(1).lock()->GetNativeViewAccessible();
  ASSERT_NE(dialog, nil);
  EXPECT_TRUE([[dialog accessibilityRole] isEqualToString:NSAccessibilityGroupRole]);
  EXPECT_TRUE([[dialog accessibilitySubrole] isEqualToString:@"AXApplicationDialog"]);
  EXPECT_TRUE([[dialog accessibilityRoleDescription]
      isEqualToString:NSAccessibilityRoleDescription(NSAccessibilityWindowRole,
                                                     NSAccessibilityDialogSubrole)]);
  EXPECT_TRUE([[dialog accessibilityLabel] isEqualToString:@"Add to Album"]);

  // A group without a role stays a plain group.
  id root = bridge->GetFlutterPlatformNodeDelegateFromID(0).lock()->GetNativeViewAccessible();
  ASSERT_NE(root, nil);
  EXPECT_TRUE([[root accessibilityRole] isEqualToString:NSAccessibilityGroupRole]);
  EXPECT_EQ([root accessibilitySubrole], nil);

  [engine shutDownEngine];
}

}  // namespace flutter::testing
