export interface BondPoint {
  x: number
  y: number
}

export interface BondNode {
  id: string
  center: BondPoint
  radius: number
}

export interface BondEdge {
  id: string
  sourceNodeId: string
  targetNodeId: string
}

export interface BondPort {
  edgeId: string
  angle: number
  shell: number
}

export interface BondPortAssignment {
  edgeId: string
  sourceAngle: number
  targetAngle: number
  sourceShell: number
  targetShell: number
}

export interface BondGeometry {
  ports: Map<string, BondPort[]>
  assignments: BondPortAssignment[]
}

interface PeerGroup {
  peerId: string
  desiredAngle: number
  edges: BondEdge[]
}

interface PeerSlot {
  peerId: string
  angle: number
  shell: number
  edges: BondEdge[]
}

export const BOND_TAU = Math.PI * 2
export const BOND_PRIMARY_SLOTS = 6
export const BOND_BUNDLE_STEP = Math.PI / 72
const MAX_BUNDLE_HALF_SPAN = Math.PI / 14

/**
 * Chemistry-style port allocation.
 *
 * Every peer gets one bond slot on the node circumference. Slots are sorted by
 * the geometric direction of the peer and then spread evenly around a full
 * circle: 2 peers = 180°, 3 = 120°, 4 = 90°, 5 = 72°, 6 = 60°. The whole ring
 * is phase-aligned to the real peer layout without changing those equal gaps.
 *
 * Multiple edges between the same pair remain inside one slot and are expanded
 * into a compact, symmetric parallel bundle. Nodes with more than six peers
 * place the surplus peers on an inner shell at a fixed angular offset, so the
 * primary key ring is never crowded or allowed to collapse onto one point.
 */
export function allocateBondPorts(nodes: BondNode[], edges: BondEdge[]): BondGeometry {
  const nodeMap = new Map(nodes.map((node) => [node.id, node]))
  const validEdges = edges.filter((edge) => (
    edge.sourceNodeId !== edge.targetNodeId
    && nodeMap.has(edge.sourceNodeId)
    && nodeMap.has(edge.targetNodeId)
  ))
  const edgeById = new Map(validEdges.map((edge) => [edge.id, edge]))

  const ports = new Map<string, BondPort[]>()
  const peerPorts = new Map<string, Map<string, BondPort[]>>()
  for (const node of nodes) {
    ports.set(node.id, [])
    const peerGroups = buildPeerGroups(node, validEdges, nodeMap)
    const slots = allocatePeerSlots(peerGroups)
    const byPeer = new Map<string, BondPort[]>()
    for (const slot of slots) {
      const angles = expandBundle(slot.angle, slot.edges.length)
      const entries = slot.edges.map((edge, index) => ({
        edgeId: edge.id,
        angle: normalizeAngle(angles[index]),
        shell: slot.shell,
      }))
      byPeer.set(slot.peerId, entries)
    }
    peerPorts.set(node.id, byPeer)
    for (const entries of byPeer.values()) ports.get(node.id)?.push(...entries)
    ports.get(node.id)?.sort((left, right) => (
      left.shell - right.shell
      || left.angle - right.angle
      || left.edgeId.localeCompare(right.edgeId)
    ))
  }

  const assignments: BondPortAssignment[] = []
  for (const edge of validEdges) {
    if (!edgeById.has(edge.id)) continue
    const sourcePort = peerPorts.get(edge.sourceNodeId)?.get(edge.targetNodeId)
      ?.find((item) => item.edgeId === edge.id)
    const targetPort = peerPorts.get(edge.targetNodeId)?.get(edge.sourceNodeId)
      ?.find((item) => item.edgeId === edge.id)
    if (!sourcePort || !targetPort) continue
    assignments.push({
      edgeId: edge.id,
      sourceAngle: sourcePort.angle,
      targetAngle: targetPort.angle,
      sourceShell: sourcePort.shell,
      targetShell: targetPort.shell,
    })
  }
  return { ports, assignments }
}

function buildPeerGroups(
  node: BondNode,
  edges: BondEdge[],
  nodeMap: Map<string, BondNode>,
): PeerGroup[] {
  const grouped = new Map<string, BondEdge[]>()
  for (const edge of edges) {
    const peerId = edge.sourceNodeId === node.id ? edge.targetNodeId
      : edge.targetNodeId === node.id ? edge.sourceNodeId : ''
    if (!peerId || peerId === node.id) continue
    const list = grouped.get(peerId) || []
    list.push(edge)
    grouped.set(peerId, list)
  }
  return [...grouped.entries()].map(([peerId, peerEdges]) => {
    const peer = nodeMap.get(peerId) as BondNode
    return {
      peerId,
      desiredAngle: normalizeAngle(Math.atan2(
        peer.center.y - node.center.y,
        peer.center.x - node.center.x,
      )),
      edges: [...peerEdges].sort((left, right) => left.id.localeCompare(right.id)),
    }
  })
}

function allocatePeerSlots(peerGroups: PeerGroup[]): PeerSlot[] {
  if (!peerGroups.length) return []
  const sorted = [...peerGroups].sort((left, right) => (
    left.desiredAngle - right.desiredAngle || left.peerId.localeCompare(right.peerId)
  ))
  const primary = sorted.slice(0, BOND_PRIMARY_SLOTS)
  const secondary = sorted.slice(BOND_PRIMARY_SLOTS)
  const primaryStep = BOND_TAU / primary.length
  const phase = findBestPhase(primary, primaryStep)
  const result: PeerSlot[] = primary.map((group, index) => ({
    peerId: group.peerId,
    angle: normalizeAngle(phase + index * primaryStep),
    shell: 0,
    edges: group.edges,
  }))
  if (!secondary.length) return result

  // The second shell alternates with the primary key ring. Its angular step is
  // derived from the total peer count so even a dense node remains regular.
  const allStep = BOND_TAU / sorted.length
  const secondaryPhase = normalizeAngle(phase + allStep / 2)
  secondary.forEach((group, index) => {
    result.push({
      peerId: group.peerId,
      angle: normalizeAngle(secondaryPhase + index * allStep),
      shell: 1,
      edges: group.edges,
    })
  })
  return result
}

function findBestPhase(sorted: PeerGroup[], step: number): number {
  let bestPhase = sorted[0]?.desiredAngle ?? 0
  let bestCost = Number.POSITIVE_INFINITY
  for (const candidate of sorted) {
    const phase = candidate.desiredAngle
    let cost = 0
    for (let index = 0; index < sorted.length; index += 1) {
      cost += circularDistance(phase + index * step, sorted[index].desiredAngle)
    }
    if (cost < bestCost - 1e-9) {
      bestCost = cost
      bestPhase = phase
    }
  }
  return bestPhase
}

function expandBundle(slotAngle: number, count: number): number[] {
  if (count <= 1) return [slotAngle]
  const available = Math.min(BOND_BUNDLE_STEP * (count - 1), MAX_BUNDLE_HALF_SPAN * 2)
  const step = available / Math.max(1, count - 1)
  return Array.from({ length: count }, (_, index) => (
    slotAngle + (index - (count - 1) / 2) * step
  ))
}

export function bondPoint(node: BondNode, angle: number, shell = 0, inset = 1): BondPoint {
  // Shell 1 is drawn slightly inside the outer circumference so its ports do
  // not visually collide with the primary key ring.
  const shellInset = shell > 0 ? Math.min(9, node.radius * 0.26) : 0
  const radius = node.radius + inset - shellInset
  return {
    x: Number((node.center.x + Math.cos(angle) * radius).toFixed(2)),
    y: Number((node.center.y + Math.sin(angle) * radius).toFixed(2)),
  }
}

export function normalizeAngle(angle: number): number {
  const normalized = angle % BOND_TAU
  return normalized < 0 ? normalized + BOND_TAU : normalized
}

export function circularDistance(left: number, right: number): number {
  const difference = Math.abs(normalizeAngle(left) - normalizeAngle(right))
  return Math.min(difference, BOND_TAU - difference)
}
