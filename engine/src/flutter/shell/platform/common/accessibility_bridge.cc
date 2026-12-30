// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "accessibility_bridge.h"

#include <algorithm>
#include <functional>
#include <unordered_set>
#include <utility>

#include "flutter/third_party/accessibility/ax/ax_tree_manager_map.h"
#include "flutter/third_party/accessibility/ax/ax_tree_update.h"
#include "flutter/third_party/accessibility/base/logging.h"

namespace flutter {  // namespace

constexpr int kHasScrollingAction =
    FlutterSemanticsAction::kFlutterSemanticsActionScrollLeft |
    FlutterSemanticsAction::kFlutterSemanticsActionScrollRight |
    FlutterSemanticsAction::kFlutterSemanticsActionScrollUp |
    FlutterSemanticsAction::kFlutterSemanticsActionScrollDown;

// The most nodes that are held back at a time. Flutter doesn't say when it
// deletes a node, so the oldest ones go.
constexpr size_t kMaxHeldNodes = 2000;

// AccessibilityBridge
AccessibilityBridge::AccessibilityBridge()
    : tree_(std::make_unique<ui::AXTree>()) {
  event_generator_.SetTree(tree_.get());
  tree_->AddObserver(static_cast<ui::AXTreeObserver*>(this));
  ui::AXTreeData data = tree_->data();
  data.tree_id = ui::AXTreeID::CreateNewAXTreeID();
  tree_->UpdateData(data);
  ui::AXTreeManagerMap::GetInstance().AddTreeManager(tree_->GetAXTreeID(),
                                                     this);
}

AccessibilityBridge::~AccessibilityBridge() {
  event_generator_.ReleaseTree();
  tree_->RemoveObserver(static_cast<ui::AXTreeObserver*>(this));
}

void AccessibilityBridge::AddFlutterSemanticsNodeUpdate(
    const FlutterSemanticsNode2& node) {
  pending_semantics_node_updates_[node.id] = FromFlutterSemanticsNode(node);
}

void AccessibilityBridge::AddFlutterSemanticsCustomActionUpdate(
    const FlutterSemanticsCustomAction2& action) {
  pending_semantics_custom_action_updates_[action.id] =
      FromFlutterSemanticsCustomAction(action);
}

void AccessibilityBridge::CommitUpdates() {
  HoldUnlistedNodes();

  // AXTree cannot move a node in a single update.
  // This must be split across two updates:
  //
  // * Update 1: remove nodes from their old parents.
  // * Update 2: re-add nodes (including their children) to their new parents.
  //
  // Update 1 deletes the whole subtree of a removed node. The nodes in it that
  // Flutter sent nothing about are added back in update 2 as they were.
  //
  // First, start by removing nodes if necessary.
  std::optional<ui::AXTreeUpdate> remove_reparented =
      CreateRemoveReparentedNodesUpdate();
  if (remove_reparented.has_value()) {
    if (!tree_->Unserialize(remove_reparented.value())) {
      FML_LOG(ERROR) << "Failed to update ui::AXTree, error: "
                     << tree_->error();
      // Drop the rejected update. Pending nodes left behind would make every
      // later update fail as well.
      pending_semantics_node_updates_.clear();
      pending_semantics_custom_action_updates_.clear();
      assert(false);
      return;
    }
  }

  // Second, apply the pending node updates. This also moves reparented nodes to
  // their new parents if needed.
  ui::AXTreeUpdate update{.tree_data = tree_->data()};

  // Figure out update order, ui::AXTree only accepts update in tree order,
  // where parent node must come before the child node in
  // ui::AXTreeUpdate.nodes. We start with picking a random node and turn the
  // entire subtree into a list. We pick another node from the remaining update,
  // and keep doing so until the update map is empty. We then concatenate the
  // lists in the reversed order, this guarantees parent updates always come
  // before child updates. If the root is in the update, it is guaranteed to
  // be the first node of the last list.
  std::vector<std::vector<SemanticsNode>> results;
  while (!pending_semantics_node_updates_.empty()) {
    auto begin = pending_semantics_node_updates_.begin();
    SemanticsNode target = begin->second;
    std::vector<SemanticsNode> sub_tree_list;
    GetSubTreeList(target, sub_tree_list);
    results.push_back(sub_tree_list);
    pending_semantics_node_updates_.erase(begin);
  }

  for (size_t i = results.size(); i > 0; i--) {
    for (const SemanticsNode& node : results[i - 1]) {
      ConvertFlutterUpdate(node, update);
    }
  }

  // The first update must set the tree's root, which is guaranteed to be the
  // last list's first node. A tree's root node never changes, though it can be
  // modified.
  if (!results.empty() && GetRootAsAXNode()->id() == ui::AXNode::kInvalidAXID) {
    FML_DCHECK(!results.back().empty());

    update.root_id = results.back().front().id;
  }

  // ui::AXTree never resets error(), so only the return value is per update.
  bool success = tree_->Unserialize(update);
  pending_semantics_node_updates_.clear();
  pending_semantics_custom_action_updates_.clear();

  if (!success) {
    FML_LOG(ERROR) << "Failed to update ui::AXTree, error: " << tree_->error();
    return;
  }
  // Handles accessibility events as the result of the semantics update.
  for (const auto& targeted_event : event_generator_) {
    auto event_target =
        GetFlutterPlatformNodeDelegateFromID(targeted_event.node->id());
    if (event_target.expired()) {
      continue;
    }

    OnAccessibilityEvent(targeted_event);
  }
  event_generator_.ClearEvents();
}

std::weak_ptr<FlutterPlatformNodeDelegate>
AccessibilityBridge::GetFlutterPlatformNodeDelegateFromID(
    AccessibilityNodeId id) const {
  const auto iter = id_wrapper_map_.find(id);
  if (iter != id_wrapper_map_.end()) {
    return iter->second;
  }

  return std::weak_ptr<FlutterPlatformNodeDelegate>();
}

const ui::AXTreeData& AccessibilityBridge::GetAXTreeData() const {
  return tree_->data();
}

const std::vector<ui::AXEventGenerator::TargetedEvent>
AccessibilityBridge::GetPendingEvents() const {
  std::vector<ui::AXEventGenerator::TargetedEvent> result(
      event_generator_.begin(), event_generator_.end());
  return result;
}

void AccessibilityBridge::OnNodeWillBeDeleted(ui::AXTree* tree,
                                              ui::AXNode* node) {}

void AccessibilityBridge::OnSubtreeWillBeDeleted(ui::AXTree* tree,
                                                 ui::AXNode* node) {}

void AccessibilityBridge::OnNodeReparented(ui::AXTree* tree, ui::AXNode* node) {
}

void AccessibilityBridge::OnRoleChanged(ui::AXTree* tree,
                                        ui::AXNode* node,
                                        ax::mojom::Role old_role,
                                        ax::mojom::Role new_role) {}

void AccessibilityBridge::OnNodeDataChanged(
    ui::AXTree* tree,
    const ui::AXNodeData& old_node_data,
    const ui::AXNodeData& new_node_data) {
  auto platform_view =
      GetFlutterPlatformNodeDelegateFromID(new_node_data.id).lock();
  if (platform_view) {
    platform_view->NodeDataChanged(old_node_data, new_node_data);
  }
}

void AccessibilityBridge::OnNodeCreated(ui::AXTree* tree, ui::AXNode* node) {
  BASE_DCHECK(node);
  id_wrapper_map_[node->id()] = CreateFlutterPlatformNodeDelegate();
  id_wrapper_map_[node->id()]->Init(
      std::static_pointer_cast<FlutterPlatformNodeDelegate::OwnerBridge>(
          shared_from_this()),
      node);
}

void AccessibilityBridge::OnNodeDeleted(ui::AXTree* tree,
                                        AccessibilityNodeId node_id) {
  BASE_DCHECK(node_id != ui::AXNode::kInvalidAXID);
  if (id_wrapper_map_.find(node_id) != id_wrapper_map_.end()) {
    id_wrapper_map_.erase(node_id);
  }
}

void AccessibilityBridge::OnAtomicUpdateFinished(
    ui::AXTree* tree,
    bool root_changed,
    const std::vector<ui::AXTreeObserver::Change>& changes) {
  // The Flutter semantics update does not include child->parent relationship
  // We have to update the relative bound offset container id here in order
  // to calculate the screen bound correctly.
  for (const auto& change : changes) {
    ui::AXNode* node = change.node;
    const ui::AXNodeData& data = node->data();
    AccessibilityNodeId offset_container_id = -1;
    if (node->parent()) {
      offset_container_id = node->parent()->id();
    }
    node->SetLocation(offset_container_id, data.relative_bounds.bounds,
                      data.relative_bounds.transform.get());
  }
}

void AccessibilityBridge::HoldUnlistedNodes() {
  if (pending_semantics_node_updates_.empty()) {
    return;
  }
  std::optional<int32_t> root_id = FindRootId();
  if (!root_id.has_value()) {
    return;
  }

  // Walk the tree as it will be after this update. A node keeps the parent it
  // has in the tree until a pending node lists it.
  std::unordered_map<int32_t, int32_t> parents{
      {root_id.value(), ui::AXNode::kInvalidAXID}};
  auto is_same_or_ancestor = [&parents](int32_t ancestor, int32_t id) {
    while (id != ancestor && id != ui::AXNode::kInvalidAXID) {
      id = parents[id];
    }
    return id == ancestor;
  };
  std::unordered_set<int32_t> listed_by_pending;
  std::vector<int32_t> to_visit{root_id.value()};
  while (!to_visit.empty()) {
    int32_t id = to_visit.back();
    to_visit.pop_back();

    auto iter = pending_semantics_node_updates_.find(id);
    if (iter == pending_semantics_node_updates_.end()) {
      for (int32_t child_id : tree_->GetFromId(id)->data().child_ids) {
        if (parents.emplace(child_id, id).second) {
          to_visit.push_back(child_id);
        }
      }
      continue;
    }

    // A reference stays valid when RestoreHeldNode adds to the map.
    SemanticsNode& node = iter->second;
    std::vector<int32_t> children;
    children.reserve(node.children_in_traversal_order.size());
    for (int32_t child_id : node.children_in_traversal_order) {
      bool has_data = pending_semantics_node_updates_.count(child_id) > 0 ||
                      tree_->GetFromId(child_id) || RestoreHeldNode(child_id);
      if (!has_data) {
        continue;
      }
      if (parents.count(child_id) > 0 && is_same_or_ancestor(child_id, id)) {
        continue;
      }
      if (!listed_by_pending.insert(child_id).second) {
        continue;
      }
      if (parents.insert_or_assign(child_id, id).second) {
        to_visit.push_back(child_id);
      }
      children.push_back(child_id);
    }
    node.children_in_traversal_order = std::move(children);
  }

  std::vector<SemanticsNode> unlisted;
  for (auto iter = pending_semantics_node_updates_.begin();
       iter != pending_semantics_node_updates_.end();) {
    if (parents.count(iter->first) > 0) {
      held_semantics_nodes_.erase(iter->first);
      ++iter;
    } else {
      unlisted.push_back(std::move(iter->second));
      iter = pending_semantics_node_updates_.erase(iter);
    }
  }

  // If the tree has the node, this update removes it with its whole subtree.
  // Hold the nodes in it that Flutter sent nothing about too, or the node would
  // come back without them.
  std::unordered_set<int32_t> held;
  for (const SemanticsNode& node : unlisted) {
    held.insert(node.id);
  }
  for (size_t i = 0; i < unlisted.size(); i++) {
    for (int32_t child_id : unlisted[i].children_in_traversal_order) {
      ui::AXNode* child = tree_->GetFromId(child_id);
      if (child && parents.count(child_id) == 0 &&
          held.insert(child_id).second) {
        SemanticsNode kept = KeepNode(*child);
        // Leave out the children that now have another parent.
        std::vector<int32_t>& children = kept.children_in_traversal_order;
        children.erase(std::remove_if(children.begin(), children.end(),
                                      [&parents](int32_t kept_child_id) {
                                        return parents.count(kept_child_id) > 0;
                                      }),
                       children.end());
        unlisted.push_back(std::move(kept));
      }
    }
  }
  for (SemanticsNode& node : unlisted) {
    HoldNode(std::move(node));
  }
}

std::optional<int32_t> AccessibilityBridge::FindRootId() const {
  // A tree that has had no update has a root without an id.
  if (GetRootAsAXNode()->id() != ui::AXNode::kInvalidAXID) {
    return GetRootAsAXNode()->id();
  }

  // This is the first update, so it has the whole tree. The root is listed by
  // no node. If that is so for more than one, most nodes are under the root.
  std::unordered_set<int32_t> listed;
  for (const auto& [id, node] : pending_semantics_node_updates_) {
    listed.insert(node.children_in_traversal_order.begin(),
                  node.children_in_traversal_order.end());
  }
  std::optional<int32_t> root_id;
  size_t root_size = 0;
  for (const auto& [id, node] : pending_semantics_node_updates_) {
    if (listed.count(id) > 0) {
      continue;
    }
    std::unordered_set<int32_t> visited{id};
    std::vector<int32_t> to_visit{id};
    while (!to_visit.empty()) {
      auto iter = pending_semantics_node_updates_.find(to_visit.back());
      to_visit.pop_back();
      if (iter == pending_semantics_node_updates_.end()) {
        continue;
      }
      for (int32_t child_id : iter->second.children_in_traversal_order) {
        if (visited.insert(child_id).second) {
          to_visit.push_back(child_id);
        }
      }
    }
    if (visited.size() > root_size ||
        (visited.size() == root_size && id < root_id.value())) {
      root_id = id;
      root_size = visited.size();
    }
  }
  return root_id;
}

void AccessibilityBridge::HoldNode(SemanticsNode node) {
  HeldNode held{.sequence = next_held_sequence_++};
  for (int32_t action_id : node.custom_accessibility_actions) {
    auto action = pending_semantics_custom_action_updates_.find(action_id);
    if (action != pending_semantics_custom_action_updates_.end()) {
      held.custom_actions.push_back(action->second);
    }
  }
  int32_t id = node.id;
  held.node = std::move(node);
  held_semantics_nodes_.insert_or_assign(id, std::move(held));

  if (held_semantics_nodes_.size() > kMaxHeldNodes) {
    held_semantics_nodes_.erase(std::min_element(
        held_semantics_nodes_.begin(), held_semantics_nodes_.end(),
        [](const auto& a, const auto& b) {
          return a.second.sequence < b.second.sequence;
        }));
  }
}

bool AccessibilityBridge::RestoreHeldNode(int32_t id) {
  auto held = held_semantics_nodes_.find(id);
  if (held == held_semantics_nodes_.end()) {
    return false;
  }
  for (SemanticsCustomAction& action : held->second.custom_actions) {
    int32_t action_id = action.id;
    pending_semantics_custom_action_updates_.emplace(action_id,
                                                     std::move(action));
  }
  pending_semantics_node_updates_.emplace(id, std::move(held->second.node));
  held_semantics_nodes_.erase(held);
  return true;
}

AccessibilityBridge::SemanticsNode AccessibilityBridge::KeepNode(
    const ui::AXNode& node) {
  SemanticsNode kept{};
  kept.id = node.id();
  kept.kept_data = std::make_shared<const ui::AXNodeData>(node.data());
  kept.children_in_traversal_order = kept.kept_data->child_ids;
  return kept;
}

std::optional<ui::AXTreeUpdate>
AccessibilityBridge::CreateRemoveReparentedNodesUpdate() {
  std::unordered_map<int32_t, ui::AXNodeData> updates;
  std::vector<int32_t> reparented_ids;

  for (const auto& node_update : pending_semantics_node_updates_) {
    for (int32_t child_id : node_update.second.children_in_traversal_order) {
      // Skip nodes that don't exist or have a parent in the current tree.
      ui::AXNode* child = tree_->GetFromId(child_id);
      if (!child) {
        continue;
      }

      // Flutter's root node should never be reparented.
      assert(child->parent());

      // Skip nodes whose parents are unchanged.
      if (child->parent()->id() == node_update.second.id) {
        continue;
      }

      // This pending update moves the current child node.
      reparented_ids.push_back(child_id);

      // Create an update to remove the child from its previous parent.
      int32_t parent_id = child->parent()->id();
      if (updates.find(parent_id) == updates.end()) {
        updates[parent_id] = tree_->GetFromId(parent_id)->data();
      }

      ui::AXNodeData* parent = &updates[parent_id];
      auto iter = std::find(parent->child_ids.begin(), parent->child_ids.end(),
                            child_id);
      FML_DCHECK(iter != parent->child_ids.end());
      if (iter != parent->child_ids.end()) {
        parent->child_ids.erase(iter);
      }
    }
  }

  if (updates.empty()) {
    return std::nullopt;
  }

  KeepReparentedSubtrees(std::move(reparented_ids));

  ui::AXTreeUpdate update{
      .tree_data = tree_->data(),
      .nodes = std::vector<ui::AXNodeData>(),
  };

  // A node removed from its parent takes its whole subtree with it, and
  // ui::AXTree rejects an update to a node that an earlier entry already
  // removed. Update the deepest parents first.
  std::vector<std::pair<int, ui::AXNodeData>> nodes_by_depth;
  for (auto& [parent_id, data] : updates) {
    int depth = 0;
    for (ui::AXNode* node = tree_->GetFromId(parent_id)->parent(); node;
         node = node->parent()) {
      depth++;
    }
    nodes_by_depth.emplace_back(depth, std::move(data));
  }
  std::sort(nodes_by_depth.begin(), nodes_by_depth.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  for (auto& entry : nodes_by_depth) {
    update.nodes.push_back(std::move(entry.second));
  }

  return update;
}

void AccessibilityBridge::KeepReparentedSubtrees(
    std::vector<int32_t> reparented_ids) {
  std::unordered_map<int32_t, int32_t> new_parents;
  for (const auto& [id, node] : pending_semantics_node_updates_) {
    for (int32_t child_id : node.children_in_traversal_order) {
      new_parents[child_id] = id;
    }
  }

  // Walk the subtrees as they will be after this update.
  std::unordered_set<int32_t> visited(reparented_ids.begin(),
                                      reparented_ids.end());
  std::vector<int32_t> to_visit = std::move(reparented_ids);
  while (!to_visit.empty()) {
    int32_t id = to_visit.back();
    to_visit.pop_back();

    auto iter = pending_semantics_node_updates_.find(id);
    if (iter == pending_semantics_node_updates_.end()) {
      ui::AXNode* node = tree_->GetFromId(id);
      if (!node) {
        // HoldUnlistedNodes left out the children without data.
        continue;
      }
      SemanticsNode kept = KeepNode(*node);
      // Leave out the children that this update moves to another parent.
      std::vector<int32_t>& children = kept.children_in_traversal_order;
      children.erase(std::remove_if(children.begin(), children.end(),
                                    [&new_parents, id](int32_t child_id) {
                                      auto parent = new_parents.find(child_id);
                                      return parent != new_parents.end() &&
                                             parent->second != id;
                                    }),
                     children.end());
      iter = pending_semantics_node_updates_.emplace(id, std::move(kept)).first;
    }

    for (int32_t child_id : iter->second.children_in_traversal_order) {
      if (visited.insert(child_id).second) {
        to_visit.push_back(child_id);
      }
    }
  }
}

// Private method.
void AccessibilityBridge::GetSubTreeList(const SemanticsNode& target,
                                         std::vector<SemanticsNode>& result) {
  result.push_back(target);
  for (int32_t child : target.children_in_traversal_order) {
    auto iter = pending_semantics_node_updates_.find(child);
    if (iter != pending_semantics_node_updates_.end()) {
      SemanticsNode node = iter->second;
      GetSubTreeList(node, result);
      pending_semantics_node_updates_.erase(iter);
    }
  }
}

void AccessibilityBridge::ConvertFlutterUpdate(const SemanticsNode& node,
                                               ui::AXTreeUpdate& tree_update) {
  if (node.kept_data) {
    ui::AXNodeData kept_data = *node.kept_data;
    kept_data.child_ids = node.children_in_traversal_order;
    tree_update.nodes.push_back(std::move(kept_data));
    return;
  }

  ui::AXNodeData node_data;
  node_data.id = node.id;
  SetRoleFromFlutterUpdate(node_data, node);
  SetStateFromFlutterUpdate(node_data, node);
  SetActionsFromFlutterUpdate(node_data, node);
  SetBooleanAttributesFromFlutterUpdate(node_data, node);
  SetIntAttributesFromFlutterUpdate(node_data, node);
  SetIntListAttributesFromFlutterUpdate(node_data, node);
  SetStringListAttributesFromFlutterUpdate(node_data, node);
  SetIdentifierFromFlutterUpdate(node_data, node);
  SetNameFromFlutterUpdate(node_data, node);
  SetValueFromFlutterUpdate(node_data, node);
  SetTooltipFromFlutterUpdate(node_data, node);
  node_data.relative_bounds.bounds.SetRect(node.rect.left, node.rect.top,
                                           node.rect.right - node.rect.left,
                                           node.rect.bottom - node.rect.top);
  node_data.relative_bounds.transform = std::make_unique<gfx::Transform>(
      node.transform.scaleX, node.transform.skewX, node.transform.transX, 0,
      node.transform.skewY, node.transform.scaleY, node.transform.transY, 0,
      node.transform.pers0, node.transform.pers1, node.transform.pers2, 0, 0, 0,
      0, 0);
  for (auto child : node.children_in_traversal_order) {
    node_data.child_ids.push_back(child);
  }
  SetTreeData(node, tree_update);
  tree_update.nodes.push_back(node_data);
}

void AccessibilityBridge::SetRoleFromFlutterUpdate(ui::AXNodeData& node_data,
                                                   const SemanticsNode& node) {
  const FlutterSemanticsFlags* flags = &node.flags;
  // A dialog is a dialog to the platform too, so a screen reader names it as
  // one when it opens ("Add to Album, dialog" on macOS; the framework's
  // `Dialog` and `AlertDialog` give their node the role). Its flags alone
  // would make it a plain group.
  switch (node.role) {
    case FlutterSemanticsRole::kFlutterSemanticsRoleDialog:
      node_data.role = ax::mojom::Role::kDialog;
      return;
    case FlutterSemanticsRole::kFlutterSemanticsRoleAlertDialog:
      node_data.role = ax::mojom::Role::kAlertDialog;
      return;
    default:
      break;
  }
  if (flags->is_button) {
    node_data.role = ax::mojom::Role::kButton;
    return;
  }
  if (flags->is_text_field) {
    node_data.role = ax::mojom::Role::kTextField;
    return;
  }
  if (flags->is_header) {
    node_data.role = ax::mojom::Role::kHeader;
    return;
  }
  if (flags->is_image) {
    node_data.role = ax::mojom::Role::kImage;
    return;
  }
  if (flags->is_link) {
    node_data.role = ax::mojom::Role::kLink;
    return;
  }

  if (flags->is_in_mutually_exclusive_group &&
      flags->is_checked != FlutterCheckState::kFlutterCheckStateNone) {
    node_data.role = ax::mojom::Role::kRadioButton;
    return;
  }
  if (flags->is_checked != FlutterCheckState::kFlutterCheckStateNone) {
    node_data.role = ax::mojom::Role::kCheckBox;
    return;
  }
  if (flags->is_toggled != FlutterTristate::kFlutterTristateNone) {
    node_data.role = ax::mojom::Role::kSwitch;
    return;
  }
  if (flags->is_slider) {
    node_data.role = ax::mojom::Role::kSlider;
    return;
  }
  // If the state cannot be derived from the flutter flags, we fallback to group
  // or static text.
  if (node.children_in_traversal_order.empty()) {
    node_data.role = ax::mojom::Role::kStaticText;
  } else {
    node_data.role = ax::mojom::Role::kGroup;
  }
}

void AccessibilityBridge::SetStateFromFlutterUpdate(ui::AXNodeData& node_data,
                                                    const SemanticsNode& node) {
  const FlutterSemanticsFlags* flags = &node.flags;
  FlutterSemanticsAction actions = node.actions;
  if (flags->is_expanded == FlutterTristate::kFlutterTristateTrue) {
    node_data.AddState(ax::mojom::State::kExpanded);
  } else if (flags->is_expanded == FlutterTristate::kFlutterTristateFalse) {
    node_data.AddState(ax::mojom::State::kCollapsed);
  }
  if (flags->is_text_field && !flags->is_read_only) {
    node_data.AddState(ax::mojom::State::kEditable);
  }
  if (flags->is_enabled == FlutterTristate::kFlutterTristateFalse) {
    node_data.SetRestriction(ax::mojom::Restriction::kDisabled);
  } else if (flags->is_read_only) {
    node_data.SetRestriction(ax::mojom::Restriction::kReadOnly);
  }
  if (node_data.role == ax::mojom::Role::kStaticText &&
      (actions & kHasScrollingAction) == 0 && node.value.empty() &&
      node.label.empty() && node.hint.empty()) {
    node_data.AddState(ax::mojom::State::kIgnored);
  } else {
    // kFlutterSemanticsFlagIsFocusable means a keyboard focusable, it is
    // different from semantics focusable.
    // TODO(chunhtai): figure out whether something is not semantics focusable.
    node_data.AddState(ax::mojom::State::kFocusable);
  }
}

void AccessibilityBridge::SetActionsFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  FlutterSemanticsAction actions = node.actions;
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionTap) {
    node_data.AddAction(ax::mojom::Action::kDoDefault);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionScrollLeft) {
    node_data.AddAction(ax::mojom::Action::kScrollLeft);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionScrollRight) {
    node_data.AddAction(ax::mojom::Action::kScrollRight);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionScrollUp) {
    node_data.AddAction(ax::mojom::Action::kScrollUp);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionScrollDown) {
    node_data.AddAction(ax::mojom::Action::kScrollDown);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionIncrease) {
    node_data.AddAction(ax::mojom::Action::kIncrement);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionDecrease) {
    node_data.AddAction(ax::mojom::Action::kDecrement);
  }
  // Every node has show on screen action.
  node_data.AddAction(ax::mojom::Action::kScrollToMakeVisible);

  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionSetSelection) {
    node_data.AddAction(ax::mojom::Action::kSetSelection);
  }
  if (actions & FlutterSemanticsAction::
                    kFlutterSemanticsActionDidGainAccessibilityFocus) {
    node_data.AddAction(ax::mojom::Action::kSetAccessibilityFocus);
  }
  if (actions & FlutterSemanticsAction::
                    kFlutterSemanticsActionDidLoseAccessibilityFocus) {
    node_data.AddAction(ax::mojom::Action::kClearAccessibilityFocus);
  }
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionCustomAction) {
    node_data.AddAction(ax::mojom::Action::kCustomAction);
  }
}

void AccessibilityBridge::SetBooleanAttributesFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  FlutterSemanticsAction actions = node.actions;
  const FlutterSemanticsFlags* flags = &node.flags;
  node_data.AddBoolAttribute(ax::mojom::BoolAttribute::kScrollable,
                             actions & kHasScrollingAction);
  node_data.AddBoolAttribute(
      ax::mojom::BoolAttribute::kClickable,
      actions & FlutterSemanticsAction::kFlutterSemanticsActionTap);
  // TODO(chunhtai): figure out if there is a node that does not clip overflow.
  node_data.AddBoolAttribute(ax::mojom::BoolAttribute::kClipsChildren,
                             !node.children_in_traversal_order.empty());
  node_data.AddBoolAttribute(
      ax::mojom::BoolAttribute::kSelected,
      flags->is_selected == FlutterTristate::kFlutterTristateTrue);
  node_data.AddBoolAttribute(ax::mojom::BoolAttribute::kEditableRoot,
                             flags->is_text_field && !flags->is_read_only);
  // Mark nodes as line breaking so that screen readers don't
  // merge all consecutive objects into one.
  // TODO(schectman): When should a node have this attribute set?
  // https://github.com/flutter/flutter/issues/118184
  node_data.AddBoolAttribute(ax::mojom::BoolAttribute::kIsLineBreakingObject,
                             true);
}

void AccessibilityBridge::SetIntAttributesFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  const FlutterSemanticsFlags* flags = &node.flags;
  node_data.AddIntAttribute(ax::mojom::IntAttribute::kTextDirection,
                            node.text_direction);

  int sel_start = node.text_selection_base;
  int sel_end = node.text_selection_extent;
  if (flags->is_text_field && !flags->is_read_only && !node.value.empty()) {
    // By default the text field selection should be at the end.
    sel_start = sel_start == -1 ? node.value.length() : sel_start;
    sel_end = sel_end == -1 ? node.value.length() : sel_end;
  }
  node_data.AddIntAttribute(ax::mojom::IntAttribute::kTextSelStart, sel_start);
  node_data.AddIntAttribute(ax::mojom::IntAttribute::kTextSelEnd, sel_end);

  if (node_data.role == ax::mojom::Role::kRadioButton ||
      node_data.role == ax::mojom::Role::kCheckBox) {
    node_data.AddIntAttribute(
        ax::mojom::IntAttribute::kCheckedState,
        static_cast<int32_t>(
            (flags->is_checked == FlutterCheckState::kFlutterCheckStateMixed)
                ? ax::mojom::CheckedState::kMixed
            : (flags->is_checked == FlutterCheckState::kFlutterCheckStateTrue)
                ? ax::mojom::CheckedState::kTrue
                : ax::mojom::CheckedState::kFalse));
  } else if (node_data.role == ax::mojom::Role::kSwitch) {
    node_data.AddIntAttribute(
        ax::mojom::IntAttribute::kCheckedState,
        static_cast<int32_t>(
            (flags->is_toggled == FlutterTristate::kFlutterTristateTrue)
                ? ax::mojom::CheckedState::kTrue
                : ax::mojom::CheckedState::kFalse));
  }
}

void AccessibilityBridge::SetIntListAttributesFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  FlutterSemanticsAction actions = node.actions;
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionCustomAction) {
    std::vector<int32_t> custom_action_ids;
    custom_action_ids.reserve(node.custom_accessibility_actions.size());
    for (size_t i = 0; i < node.custom_accessibility_actions.size(); i++) {
      custom_action_ids.push_back(node.custom_accessibility_actions[i]);
    }
    node_data.AddIntListAttribute(ax::mojom::IntListAttribute::kCustomActionIds,
                                  custom_action_ids);
  }
}

void AccessibilityBridge::SetStringListAttributesFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  FlutterSemanticsAction actions = node.actions;
  if (actions & FlutterSemanticsAction::kFlutterSemanticsActionCustomAction) {
    std::vector<std::string> custom_action_description;
    for (size_t i = 0; i < node.custom_accessibility_actions.size(); i++) {
      auto iter = pending_semantics_custom_action_updates_.find(
          node.custom_accessibility_actions[i]);
      BASE_DCHECK(iter != pending_semantics_custom_action_updates_.end());
      custom_action_description.push_back(iter->second.label);
    }
    node_data.AddStringListAttribute(
        ax::mojom::StringListAttribute::kCustomActionDescriptions,
        custom_action_description);
  }
}

void AccessibilityBridge::SetIdentifierFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  node_data.AddStringAttribute(ax::mojom::StringAttribute::kIdentifier,
                               node.identifier);
}

void AccessibilityBridge::SetNameFromFlutterUpdate(ui::AXNodeData& node_data,
                                                   const SemanticsNode& node) {
  node_data.SetName(node.label);
}

void AccessibilityBridge::SetValueFromFlutterUpdate(ui::AXNodeData& node_data,
                                                    const SemanticsNode& node) {
  node_data.SetValue(node.value);
}

void AccessibilityBridge::SetTooltipFromFlutterUpdate(
    ui::AXNodeData& node_data,
    const SemanticsNode& node) {
  node_data.SetTooltip(node.tooltip);
}

void AccessibilityBridge::SetTreeData(const SemanticsNode& node,
                                      ui::AXTreeUpdate& tree_update) {
  const FlutterSemanticsFlags* flags = &node.flags;
  // Set selection of the focused node if:
  // 1. this text field has a valid selection
  // 2. this text field doesn't have a valid selection but had selection stored
  //    in the tree.
  if (flags->is_text_field &&
      flags->is_focused == FlutterTristate::kFlutterTristateTrue) {
    if (node.text_selection_base != -1) {
      tree_update.tree_data.sel_anchor_object_id = node.id;
      tree_update.tree_data.sel_anchor_offset = node.text_selection_base;
      tree_update.tree_data.sel_focus_object_id = node.id;
      tree_update.tree_data.sel_focus_offset = node.text_selection_extent;
      tree_update.has_tree_data = true;
    } else if (tree_update.tree_data.sel_anchor_object_id == node.id) {
      tree_update.tree_data.sel_anchor_object_id = ui::AXNode::kInvalidAXID;
      tree_update.tree_data.sel_anchor_offset = -1;
      tree_update.tree_data.sel_focus_object_id = ui::AXNode::kInvalidAXID;
      tree_update.tree_data.sel_focus_offset = -1;
      tree_update.has_tree_data = true;
    }
  }

  if (flags->is_focused == FlutterTristate::kFlutterTristateTrue &&
      tree_update.tree_data.focus_id != node.id) {
    tree_update.tree_data.focus_id = node.id;
    tree_update.has_tree_data = true;
  } else if (flags->is_focused != FlutterTristate::kFlutterTristateTrue &&
             tree_update.tree_data.focus_id == node.id) {
    tree_update.tree_data.focus_id = ui::AXNode::kInvalidAXID;
    tree_update.has_tree_data = true;
  }
}

AccessibilityBridge::SemanticsNode
AccessibilityBridge::FromFlutterSemanticsNode(
    const FlutterSemanticsNode2& flutter_node) {
  SemanticsNode result;
  result.id = flutter_node.id;
  FML_DCHECK(flutter_node.flags2)
      << "FlutterSemanticsNode2::flags2 must not be null";

  result.flags = *flutter_node.flags2;
  result.actions = flutter_node.actions;
  result.heading_level = flutter_node.heading_level;
  result.text_selection_base = flutter_node.text_selection_base;
  result.text_selection_extent = flutter_node.text_selection_extent;
  result.scroll_child_count = flutter_node.scroll_child_count;
  result.scroll_index = flutter_node.scroll_index;
  result.scroll_position = flutter_node.scroll_position;
  result.scroll_extent_max = flutter_node.scroll_extent_max;
  result.scroll_extent_min = flutter_node.scroll_extent_min;
  if (flutter_node.label) {
    result.label = std::string(flutter_node.label);
  }
  if (flutter_node.hint) {
    result.hint = std::string(flutter_node.hint);
  }
  if (flutter_node.value) {
    result.value = std::string(flutter_node.value);
  }
  if (flutter_node.increased_value) {
    result.increased_value = std::string(flutter_node.increased_value);
  }
  if (flutter_node.decreased_value) {
    result.decreased_value = std::string(flutter_node.decreased_value);
  }
  if (flutter_node.tooltip) {
    result.tooltip = std::string(flutter_node.tooltip);
  }
  result.text_direction = flutter_node.text_direction;
  result.rect = flutter_node.rect;
  result.transform = flutter_node.transform;
  if (flutter_node.child_count > 0) {
    result.children_in_traversal_order = std::vector<int32_t>(
        flutter_node.children_in_traversal_order,
        flutter_node.children_in_traversal_order + flutter_node.child_count);
  }
  if (flutter_node.custom_accessibility_actions_count > 0) {
    result.custom_accessibility_actions = std::vector<int32_t>(
        flutter_node.custom_accessibility_actions,
        flutter_node.custom_accessibility_actions +
            flutter_node.custom_accessibility_actions_count);
  }
  if (flutter_node.identifier) {
    result.identifier = std::string(flutter_node.identifier);
  }
  result.role = flutter_node.role;
  return result;
}

AccessibilityBridge::SemanticsCustomAction
AccessibilityBridge::FromFlutterSemanticsCustomAction(
    const FlutterSemanticsCustomAction2& flutter_custom_action) {
  SemanticsCustomAction result;
  result.id = flutter_custom_action.id;
  result.override_action = flutter_custom_action.override_action;
  if (flutter_custom_action.label) {
    result.label = std::string(flutter_custom_action.label);
  }
  if (flutter_custom_action.hint) {
    result.hint = std::string(flutter_custom_action.hint);
  }
  return result;
}

void AccessibilityBridge::SetLastFocusedId(AccessibilityNodeId node_id) {
  if (last_focused_id_ != node_id) {
    auto last_focused_child =
        GetFlutterPlatformNodeDelegateFromID(last_focused_id_);
    if (!last_focused_child.expired()) {
      DispatchAccessibilityAction(
          last_focused_id_,
          FlutterSemanticsAction::
              kFlutterSemanticsActionDidLoseAccessibilityFocus,
          {});
    }
    last_focused_id_ = node_id;
  }
}

AccessibilityNodeId AccessibilityBridge::GetLastFocusedId() {
  return last_focused_id_;
}

gfx::NativeViewAccessible AccessibilityBridge::GetNativeAccessibleFromId(
    AccessibilityNodeId id) {
  auto platform_node_delegate = GetFlutterPlatformNodeDelegateFromID(id).lock();
  if (!platform_node_delegate) {
    return nullptr;
  }
  return platform_node_delegate->GetNativeViewAccessible();
}

gfx::RectF AccessibilityBridge::RelativeToGlobalBounds(const ui::AXNode* node,
                                                       bool& offscreen,
                                                       bool clip_bounds) {
  return tree_->RelativeToTreeBounds(node, gfx::RectF(), &offscreen,
                                     clip_bounds);
}

ui::AXNode* AccessibilityBridge::GetNodeFromTree(
    ui::AXTreeID tree_id,
    ui::AXNode::AXID node_id) const {
  return GetNodeFromTree(node_id);
}

ui::AXNode* AccessibilityBridge::GetNodeFromTree(
    ui::AXNode::AXID node_id) const {
  return tree_->GetFromId(node_id);
}

ui::AXTreeID AccessibilityBridge::GetTreeID() const {
  return tree_->GetAXTreeID();
}

ui::AXTreeID AccessibilityBridge::GetParentTreeID() const {
  return ui::AXTreeIDUnknown();
}

ui::AXNode* AccessibilityBridge::GetRootAsAXNode() const {
  return tree_->root();
}

ui::AXNode* AccessibilityBridge::GetParentNodeFromParentTreeAsAXNode() const {
  return nullptr;
}

ui::AXTree* AccessibilityBridge::GetTree() const {
  return tree_.get();
}

ui::AXPlatformNode* AccessibilityBridge::GetPlatformNodeFromTree(
    const ui::AXNode::AXID node_id) const {
  auto platform_delegate_weak = GetFlutterPlatformNodeDelegateFromID(node_id);
  auto platform_delegate = platform_delegate_weak.lock();
  if (!platform_delegate) {
    return nullptr;
  }
  return platform_delegate->GetPlatformNode();
}

ui::AXPlatformNode* AccessibilityBridge::GetPlatformNodeFromTree(
    const ui::AXNode& node) const {
  return GetPlatformNodeFromTree(node.id());
}

ui::AXPlatformNodeDelegate* AccessibilityBridge::RootDelegate() const {
  return GetFlutterPlatformNodeDelegateFromID(GetRootAsAXNode()->id())
      .lock()
      .get();
}

}  // namespace flutter
