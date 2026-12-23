export interface LayoutNode {
  id: string
  areaId?: string
  nodeKind?: string
  layoutX?: number | null
  layoutY?: number | null
}

export interface LayoutEdge {
  id: string
  sourceNodeId: string
  targetNodeId: string
}

export interface LayoutScenario {
  id: string
  name?: string
  color?: string
  nodeIds: string[]
  linkedScenarioIds?: string[]
}

export interface LayoutPoint {
  x: number
  y: number
}

export interface LayoutRect {
  x: number
  y: number
  width: number
  height: number
}

export interface LayoutGroup extends LayoutRect {
  id: string
  kind: 'SCENARIO' | 'UNASSIGNED'
  scenarioId?: string
  name: string
  color: string
  nodeIds: string[]
  headerHeight: number
  contentX: number
  contentY: number
}

export interface TopologyLayoutResult {
  positions: Record<string, LayoutPoint>
  groups: LayoutGroup[]
  width: number
  height: number
}

export const TOPOLOGY_NODE_WIDTH = 164
export const TOPOLOGY_NODE_HEIGHT = 64
export const TOPOLOGY_NODE_HALF_WIDTH = TOPOLOGY_NODE_WIDTH / 2
export const TOPOLOGY_NODE_HALF_HEIGHT = TOPOLOGY_NODE_HEIGHT / 2
export const TOPOLOGY_CANVAS_MIN_WIDTH = 880
export const TOPOLOGY_GROUP_HEADER_HEIGHT = 38
export const TOPOLOGY_GROUP_PADDING = 18
export const TOPOLOGY_GROUP_CONTENT_TOP_GAP = 12
export const TOPOLOGY_NODE_GAP_X = 24
export const TOPOLOGY_NODE_GAP_Y = 28
export const TOPOLOGY_GROUP_GAP_X = 20
export const TOPOLOGY_GROUP_GAP_Y = 24
export const TOPOLOGY_MAX_GROUP_COLUMNS = 3

const CANVAS_LEFT = 24
const CANVAS_TOP = 26
const CANVAS_RIGHT = 24
const CANVAS_BOTTOM = 26
const UNASSIGNED_COLOR = '#77847a'

interface ScenarioCandidate extends LayoutScenario {
  order: number
  memberIds: string[]
}

interface WorkingGroup {
  id: string
  kind: 'SCENARIO' | 'UNASSIGNED'
  scenarioId?: string
  name: string
  color: string
  nodeIds: string[]
  order: number
}

/**
 * Deterministic industrial topology layout.
 *
 * The algorithm deliberately separates three concerns:
 * 1. Scenario closure assignment (shared nodes are assigned to their strongest closure).
 * 2. Closure splitting and packing (connected unassigned assets never become one junk drawer).
 * 3. Node placement (edge-aware ordering inside a closure, collision-free rectangular packing).
 */
export function computeTopologyLayout(
  nodes: LayoutNode[],
  edges: LayoutEdge[],
  scenarios: LayoutScenario[],
): TopologyLayoutResult {
  const validIds = nodes.map((node) => node.id)
  if (!validIds.length) {
    return { positions: {}, groups: [], width: TOPOLOGY_CANVAS_MIN_WIDTH, height: 540 }
  }

  const idSet = new Set(validIds)
  const validEdges = edges.filter((edge) => (
    edge.sourceNodeId !== edge.targetNodeId
    && idSet.has(edge.sourceNodeId)
    && idSet.has(edge.targetNodeId)
  ))
  const adjacency = buildAdjacency(validIds, validEdges)
  const scenarioCandidates = prepareScenarios(scenarios, idSet)
  const primaryScenario = assignPrimaryScenarios(validIds, adjacency, scenarioCandidates)
  const workingGroups = buildWorkingGroups(validIds, nodes, validEdges, adjacency, scenarioCandidates, primaryScenario)
  const orderedGroups = orderWorkingGroups(workingGroups, validEdges)
  const packed = packGroups(orderedGroups, validEdges)

  return packed
}

/** Backward-compatible helper for callers that only need node positions. */
export function computeAutoLayout(
  nodes: LayoutNode[],
  edges: LayoutEdge[],
  scenarios: LayoutScenario[],
): Record<string, LayoutPoint> {
  return computeTopologyLayout(nodes, edges, scenarios).positions
}

function buildAdjacency(ids: string[], edges: LayoutEdge[]): Map<string, Set<string>> {
  const adjacency = new Map<string, Set<string>>()
  for (const id of ids) adjacency.set(id, new Set())
  for (const edge of edges) {
    adjacency.get(edge.sourceNodeId)?.add(edge.targetNodeId)
    adjacency.get(edge.targetNodeId)?.add(edge.sourceNodeId)
  }
  return adjacency
}

function prepareScenarios(scenarios: LayoutScenario[], validIds: Set<string>): ScenarioCandidate[] {
  return scenarios.map((scenario, order) => {
    const memberIds = [...new Set(scenario.nodeIds.filter((id) => validIds.has(id)))]
    return { ...scenario, order, memberIds }
  }).filter((scenario) => scenario.memberIds.length > 0)
}

function assignPrimaryScenarios(
  ids: string[],
  adjacency: Map<string, Set<string>>,
  scenarios: ScenarioCandidate[],
): Map<string, string> {
  const memberships = new Map<string, ScenarioCandidate[]>()
  for (const id of ids) memberships.set(id, [])
  for (const scenario of scenarios) {
    for (const id of scenario.memberIds) memberships.get(id)?.push(scenario)
  }

  const assignment = new Map<string, string>()
  for (const id of ids) {
    const candidates = memberships.get(id) || []
    if (!candidates.length) continue
    if (candidates.length === 1) {
      assignment.set(id, candidates[0].id)
      continue
    }

    const ranked = [...candidates].sort((a, b) => {
      const scoreDifference = scenarioAffinity(id, b, adjacency) - scenarioAffinity(id, a, adjacency)
      if (scoreDifference !== 0) return scoreDifference
      if (a.memberIds.length !== b.memberIds.length) return b.memberIds.length - a.memberIds.length
      return a.order - b.order
    })
    assignment.set(id, ranked[0].id)
  }
  return assignment
}

function scenarioAffinity(
  nodeId: string,
  scenario: ScenarioCandidate,
  adjacency: Map<string, Set<string>>,
): number {
  const neighbours = adjacency.get(nodeId) || new Set<string>()
  const memberSet = new Set(scenario.memberIds)
  let internalDegree = 0
  for (const neighbour of neighbours) {
    if (memberSet.has(neighbour)) internalDegree += 1
  }
  // Internal edges dominate. The small size bonus keeps a node in the richer
  // closure when both closures are otherwise tied.
  return internalDegree * 1000 + scenario.memberIds.length
}

function buildWorkingGroups(
  ids: string[],
  nodes: LayoutNode[],
  edges: LayoutEdge[],
  adjacency: Map<string, Set<string>>,
  scenarios: ScenarioCandidate[],
  primaryScenario: Map<string, string>,
): WorkingGroup[] {
  const groups: WorkingGroup[] = []
  for (const scenario of scenarios) {
    const memberIds = scenario.memberIds.filter((id) => primaryScenario.get(id) === scenario.id)
    if (!memberIds.length) continue
    groups.push({
      id: `scenario:${scenario.id}`,
      kind: 'SCENARIO',
      scenarioId: scenario.id,
      name: scenario.name || '未命名场景',
      color: validColor(scenario.color) || '#2f7d6d',
      nodeIds: orderNodesForClosure(memberIds, adjacency),
      order: scenario.order,
    })
  }

  const unassigned = ids.filter((id) => !primaryScenario.has(id))
  const unassignedGroups = splitUnassignedComponents(unassigned, adjacency, nodes)
  unassignedGroups.forEach((nodeIds, index) => {
    groups.push({
      id: `unassigned:${index + 1}`,
      kind: 'UNASSIGNED',
      name: unassignedGroups.length === 1 ? '未归类资产' : `未归类资产 ${String(index + 1).padStart(2, '0')}`,
      color: UNASSIGNED_COLOR,
      nodeIds: orderNodesForClosure(nodeIds, adjacency),
      order: scenarios.length + index,
    })
  })

  // Edges are not needed for the split itself, but touching the argument here
  // documents that closure membership is independent from physical connectivity.
  void edges
  return groups
}

function splitUnassignedComponents(
  unassigned: string[],
  adjacency: Map<string, Set<string>>,
  nodes: LayoutNode[],
): string[][] {
  const remaining = new Set(unassigned)
  const components: string[][] = []
  while (remaining.size) {
    const start = [...remaining].sort()[0]
    const component: string[] = []
    const queue = [start]
    remaining.delete(start)
    while (queue.length) {
      const current = queue.shift() as string
      component.push(current)
      const neighbours = [...(adjacency.get(current) || [])].sort()
      for (const neighbour of neighbours) {
        if (!remaining.delete(neighbour)) continue
        queue.push(neighbour)
      }
    }
    components.push(component)
  }

  const chunks: string[][] = []
  const isolatedBuckets = new Map<string, string[]>()
  for (const component of components.sort((a, b) => b.length - a.length || a[0].localeCompare(b[0]))) {
    if (component.length === 1) {
      const node = nodes.find((item) => item.id === component[0])
      const key = `${node?.areaId || 'no-area'}|${node?.nodeKind || 'UNKNOWN'}`
      const bucket = isolatedBuckets.get(key) || []
      bucket.push(component[0])
      isolatedBuckets.set(key, bucket)
      continue
    }
    if (component.length <= 6) {
      chunks.push(component)
      continue
    }
    for (let offset = 0; offset < component.length; offset += 4) {
      chunks.push(component.slice(offset, offset + 4))
    }
  }
  for (const bucket of isolatedBuckets.values()) {
    for (let offset = 0; offset < bucket.length; offset += 4) {
      chunks.push(bucket.slice(offset, offset + 4))
    }
  }
  return chunks
}

function orderNodesForClosure(
  ids: string[],
  adjacency: Map<string, Set<string>>,
): string[] {
  if (ids.length < 3) return [...ids].sort()
  const idSet = new Set(ids)
  const degree = new Map(ids.map((id) => [id, countInternalNeighbours(id, idSet, adjacency)]))
  const visited = new Set<string>()
  const ordered: string[] = []

  const starts = [...ids].sort((a, b) => (
    (degree.get(b) || 0) - (degree.get(a) || 0) || a.localeCompare(b)
  ))
  for (const start of starts) {
    if (visited.has(start)) continue
    const queue = [start]
    visited.add(start)
    while (queue.length) {
      const current = queue.shift() as string
      ordered.push(current)
      const neighbours = [...(adjacency.get(current) || [])]
        .filter((id) => idSet.has(id) && !visited.has(id))
        .sort((a, b) => (
          (degree.get(b) || 0) - (degree.get(a) || 0) || a.localeCompare(b)
        ))
      for (const neighbour of neighbours) {
        visited.add(neighbour)
        queue.push(neighbour)
      }
    }
  }

  // Barycentric passes reduce edge crossings inside a closure while retaining
  // the deterministic traversal order as the stable tie-breaker.
  const rank = new Map(ordered.map((id, index) => [id, index]))
  for (let pass = 0; pass < 3; pass += 1) {
    const scored = ordered.map((id) => {
      const ranks: number[] = []
      for (const neighbour of adjacency.get(id) || []) {
        if (rank.has(neighbour)) ranks.push(rank.get(neighbour) as number)
      }
      return {
        id,
        score: ranks.length ? ranks.reduce((sum, value) => sum + value, 0) / ranks.length : rank.get(id) || 0,
        stable: rank.get(id) || 0,
      }
    })
    scored.sort((a, b) => a.score - b.score || a.stable - b.stable)
    scored.forEach((item, index) => rank.set(item.id, index))
    ordered.splice(0, ordered.length, ...scored.map((item) => item.id))
  }
  return ordered
}

function countInternalNeighbours(
  id: string,
  idSet: Set<string>,
  adjacency: Map<string, Set<string>>,
): number {
  let count = 0
  for (const neighbour of adjacency.get(id) || []) {
    if (idSet.has(neighbour)) count += 1
  }
  return count
}

function orderWorkingGroups(groups: WorkingGroup[], edges: LayoutEdge[]): WorkingGroup[] {
  const scenarioGroups = groups.filter((group) => group.kind === 'SCENARIO')
  const unassignedGroups = groups.filter((group) => group.kind === 'UNASSIGNED')
  const byGroupId = new Map(scenarioGroups.map((group) => [group.id, group]))
  const nodeToGroup = new Map<string, WorkingGroup>()
  for (const group of scenarioGroups) {
    for (const id of group.nodeIds) nodeToGroup.set(id, group)
  }

  const degree = new Map<string, number>()
  for (const group of scenarioGroups) degree.set(group.id, 0)
  for (const edge of edges) {
    const source = nodeToGroup.get(edge.sourceNodeId)
    const target = nodeToGroup.get(edge.targetNodeId)
    if (!source || !target || source.id === target.id) continue
    degree.set(source.id, (degree.get(source.id) || 0) + 1)
    degree.set(target.id, (degree.get(target.id) || 0) + 1)
  }

  const orderedScenarioIds: string[] = []
  const visited = new Set<string>()
  const starts = [...scenarioGroups].sort((a, b) => (
    (degree.get(b.id) || 0) - (degree.get(a.id) || 0)
    || b.nodeIds.length - a.nodeIds.length
    || a.order - b.order
  ))
  for (const start of starts) {
    if (visited.has(start.id)) continue
    const queue = [start]
    visited.add(start.id)
    while (queue.length) {
      const current = queue.shift() as WorkingGroup
      orderedScenarioIds.push(current.id)
      const neighbourGroups: WorkingGroup[] = []
      for (const id of current.nodeIds) {
        for (const edge of edges) {
          const otherId = edge.sourceNodeId === id ? edge.targetNodeId
            : edge.targetNodeId === id ? edge.sourceNodeId : ''
          const other = otherId ? nodeToGroup.get(otherId) : undefined
          if (other && !visited.has(other.id) && !neighbourGroups.some((item) => item.id === other.id)) {
            neighbourGroups.push(other)
          }
        }
      }
      neighbourGroups.sort((a, b) => (
        (degree.get(b.id) || 0) - (degree.get(a.id) || 0)
        || b.nodeIds.length - a.nodeIds.length
        || a.order - b.order
      ))
      for (const neighbour of neighbourGroups) {
        visited.add(neighbour.id)
        queue.push(neighbour)
      }
    }
  }

  const ordered = orderedScenarioIds
    .map((id) => byGroupId.get(id))
    .filter((group): group is WorkingGroup => Boolean(group))
  unassignedGroups.sort((a, b) => b.nodeIds.length - a.nodeIds.length || a.order - b.order)
  return [...ordered, ...unassignedGroups]
}

function packGroups(groups: WorkingGroup[], edges: LayoutEdge[]): TopologyLayoutResult {
  const positions: Record<string, LayoutPoint> = {}
  const resultGroups: LayoutGroup[] = []
  const contentWidth = TOPOLOGY_CANVAS_MIN_WIDTH - CANVAS_LEFT - CANVAS_RIGHT
  const shelves: Array<{ y: number; height: number; nextX: number }> = []
  let cursorY = CANVAS_TOP
  let maxRight = CANVAS_LEFT + contentWidth

  const packingOrder = [...groups].sort((a, b) => {
    const widthDifference = groupWidth(b.nodeIds.length) - groupWidth(a.nodeIds.length)
    return widthDifference || a.order - b.order
  })

  for (const group of packingOrder) {
    const columns = chooseGroupColumns(group.nodeIds.length)
    const rows = Math.ceil(group.nodeIds.length / columns)
    const width = groupWidth(group.nodeIds.length)
    const height = TOPOLOGY_GROUP_HEADER_HEIGHT
      + TOPOLOGY_GROUP_CONTENT_TOP_GAP
      + rows * TOPOLOGY_NODE_HEIGHT
      + Math.max(0, rows - 1) * TOPOLOGY_NODE_GAP_Y
      + TOPOLOGY_GROUP_PADDING

    let shelf = shelves.find((candidate) => (
      height <= candidate.height
      && candidate.nextX + width <= CANVAS_LEFT + contentWidth
    ))
    if (!shelf) {
      shelf = { y: cursorY, height, nextX: CANVAS_LEFT }
      shelves.push(shelf)
      cursorY += height + TOPOLOGY_GROUP_GAP_Y
    }
    const cursorX = shelf.nextX
    const groupY = shelf.y

    const contentX = cursorX + TOPOLOGY_GROUP_PADDING
    const contentY = groupY + TOPOLOGY_GROUP_HEADER_HEIGHT + TOPOLOGY_GROUP_CONTENT_TOP_GAP
    group.nodeIds.forEach((id, index) => {
      const column = index % columns
      const row = Math.floor(index / columns)
      positions[id] = {
        x: contentX + column * (TOPOLOGY_NODE_WIDTH + TOPOLOGY_NODE_GAP_X),
        y: contentY + row * (TOPOLOGY_NODE_HEIGHT + TOPOLOGY_NODE_GAP_Y),
      }
    })
    resultGroups.push({
      id: group.id,
      kind: group.kind,
      scenarioId: group.scenarioId,
      name: group.name,
      color: group.color,
      nodeIds: group.nodeIds,
      x: cursorX,
      y: groupY,
      width,
      height,
      headerHeight: TOPOLOGY_GROUP_HEADER_HEIGHT,
      contentX,
      contentY,
    })

    maxRight = Math.max(maxRight, cursorX + width)
    shelf.nextX = cursorX + width + TOPOLOGY_GROUP_GAP_X
  }

  const maxBottom = shelves.length
    ? Math.max(...shelves.map((shelf) => shelf.y + shelf.height))
    : CANVAS_TOP
  return {
    positions,
    groups: resultGroups,
    width: Math.max(TOPOLOGY_CANVAS_MIN_WIDTH, maxRight + CANVAS_RIGHT),
    height: Math.max(540, maxBottom + CANVAS_BOTTOM),
  }
}

function groupWidth(nodeCount: number): number {
  const columns = chooseGroupColumns(nodeCount)
  return TOPOLOGY_GROUP_PADDING * 2
    + columns * TOPOLOGY_NODE_WIDTH
    + Math.max(0, columns - 1) * TOPOLOGY_NODE_GAP_X
}

function chooseGroupColumns(nodeCount: number): number {
  // Four-node closures read better as a 2x2 block than as a 3+1 row. Keep
  // larger closures on three-column buses so the topology remains compact.
  if (nodeCount === 4) return 2
  return Math.min(TOPOLOGY_MAX_GROUP_COLUMNS, Math.max(1, nodeCount))
}

function validColor(value?: string): string {
  return value && /^#[0-9a-f]{6}$/i.test(value) ? value : ''
}

export function nodeRect(position: LayoutPoint): LayoutRect {
  return {
    x: position.x,
    y: position.y,
    width: TOPOLOGY_NODE_WIDTH,
    height: TOPOLOGY_NODE_HEIGHT,
  }
}

export function defaultCanvasSize(nodes: Array<{ x: number; y: number }>): { width: number; height: number } {
  let maxX = TOPOLOGY_CANVAS_MIN_WIDTH
  let maxY = 540
  for (const item of nodes) {
    maxX = Math.max(maxX, item.x + TOPOLOGY_NODE_WIDTH + 28)
    maxY = Math.max(maxY, item.y + TOPOLOGY_NODE_HEIGHT + 32)
  }
  return { width: maxX, height: maxY }
}
