import type { LayoutPoint, LayoutRect } from './topologyLayout'

export interface OrthogonalRoute {
  path: string
  labelX: number
  labelY: number
  bends: Array<{ x: number; y: number }>
}

interface Port {
  point: LayoutPoint
  penalty: number
}

interface HeapEntry {
  cost: number
  pointIndex: number
  direction: number
  state: number
}

const PORT_GAP = 10
const OBSTACLE_GAP = 9
const TURN_PENALTY = 24
const EPSILON = 0.01
const DIRECTION_LEFT = 0
const DIRECTION_RIGHT = 1
const DIRECTION_UP = 2
const DIRECTION_DOWN = 3
const DIRECTION_NONE = 4
const STATE_DIRECTIONS = 5

/**
 * Finds an obstacle-aware orthogonal trace between two node boxes.
 *
 * The router builds a sparse visibility grid from node boundaries and routing
 * channels. This keeps paths on PCB-style horizontal/vertical tracks instead
 * of drawing straight center-to-center lines through unrelated equipment.
 */
export function orthogonalRoute(
  source: LayoutRect,
  target: LayoutRect,
  obstacles: LayoutRect[],
  bounds: { width: number; height: number },
): OrthogonalRoute {
  const sourceCenter = rectCenter(source)
  const targetCenter = rectCenter(target)
  const sourcePorts = buildPorts(source, targetCenter)
  const targetPorts = buildPorts(target, sourceCenter)
  const inflated = obstacles
    .filter((rect) => rect.width > 0 && rect.height > 0)
    .map(inflateRect)
  const xs = buildAxisCoordinates(source, target, inflated, 'x', bounds.width, [
    ...sourcePorts.map((port) => port.point.x),
    ...targetPorts.map((port) => port.point.x),
  ])
  const ys = buildAxisCoordinates(source, target, inflated, 'y', bounds.height, [
    ...sourcePorts.map((port) => port.point.y),
    ...targetPorts.map((port) => port.point.y),
  ])
  const xIndex = new Map(xs.map((value, index) => [valueKey(value), index]))
  const yIndex = new Map(ys.map((value, index) => [valueKey(value), index]))
  const nx = xs.length
  const ny = ys.length
  const blocked = new Uint8Array(nx * ny)
  for (let xi = 0; xi < nx; xi += 1) {
    for (let yi = 0; yi < ny; yi += 1) {
      if (inflated.some((rect) => pointInsideRect(xs[xi], ys[yi], rect))) {
        blocked[yi * nx + xi] = 1
      }
    }
  }

  const pointIndex = (xi: number, yi: number) => yi * nx + xi
  const stateCount = nx * ny * STATE_DIRECTIONS
  const distance = new Float64Array(stateCount)
  distance.fill(Number.POSITIVE_INFINITY)
  const previous = new Int32Array(stateCount)
  previous.fill(-1)
  const heap = new MinHeap()
  const goals = new Map<number, number>()

  for (const port of sourcePorts) {
    const xi = xIndex.get(valueKey(port.point.x))
    const yi = yIndex.get(valueKey(port.point.y))
    if (xi === undefined || yi === undefined) continue
    const index = pointIndex(xi, yi)
    if (blocked[index]) continue
    const state = stateId(index, DIRECTION_NONE)
    if (port.penalty < distance[state]) {
      distance[state] = port.penalty
      heap.push({ cost: port.penalty, pointIndex: index, direction: DIRECTION_NONE, state })
    }
  }
  for (const port of targetPorts) {
    const xi = xIndex.get(valueKey(port.point.x))
    const yi = yIndex.get(valueKey(port.point.y))
    if (xi === undefined || yi === undefined) continue
    const index = pointIndex(xi, yi)
    if (!blocked[index]) goals.set(index, Math.min(goals.get(index) ?? Number.POSITIVE_INFINITY, port.penalty))
  }

  let bestGoalState = -1
  let bestGoalCost = Number.POSITIVE_INFINITY
  while (heap.size) {
    const current = heap.pop() as HeapEntry
    if (current.cost !== distance[current.state]) continue
    if (current.cost >= bestGoalCost) break
    const targetPenalty = goals.get(current.pointIndex)
    if (targetPenalty !== undefined) {
      const total = current.cost + targetPenalty
      if (total < bestGoalCost) {
        bestGoalCost = total
        bestGoalState = current.state
      }
    }

    const xi = current.pointIndex % nx
    const yi = Math.floor(current.pointIndex / nx)
    const neighbours = [
      { xi: xi - 1, yi, direction: DIRECTION_LEFT },
      { xi: xi + 1, yi, direction: DIRECTION_RIGHT },
      { xi, yi: yi - 1, direction: DIRECTION_UP },
      { xi, yi: yi + 1, direction: DIRECTION_DOWN },
    ]
    for (const neighbour of neighbours) {
      if (neighbour.xi < 0 || neighbour.xi >= nx || neighbour.yi < 0 || neighbour.yi >= ny) continue
      const nextIndex = pointIndex(neighbour.xi, neighbour.yi)
      if (blocked[nextIndex]) continue
      if (!segmentClear(xs[xi], ys[yi], xs[neighbour.xi], ys[neighbour.yi], inflated)) continue
      const length = Math.abs(xs[neighbour.xi] - xs[xi]) + Math.abs(ys[neighbour.yi] - ys[yi])
      const turnCost = current.direction !== DIRECTION_NONE && current.direction !== neighbour.direction
        ? TURN_PENALTY
        : 0
      const nextState = stateId(nextIndex, neighbour.direction)
      const nextCost = current.cost + length + turnCost
      if (nextCost + EPSILON >= distance[nextState]) continue
      distance[nextState] = nextCost
      previous[nextState] = current.state
      heap.push({ cost: nextCost, pointIndex: nextIndex, direction: neighbour.direction, state: nextState })
    }
  }

  if (bestGoalState < 0) {
    return octilinearRoute(sourceCenter, targetCenter)
  }

  const pointIndices: number[] = []
  let cursor = bestGoalState
  while (cursor >= 0) {
    pointIndices.push(Math.floor(cursor / STATE_DIRECTIONS))
    cursor = previous[cursor]
  }
  pointIndices.reverse()
  const rawPoints = pointIndices.map((index) => ({
    x: xs[index % nx],
    y: ys[Math.floor(index / nx)],
  }))
  const points = simplifyPoints(rawPoints)
  return buildRoute(points)
}

function buildPorts(rect: LayoutRect, toward: LayoutPoint): Port[] {
  const center = rectCenter(rect)
  const dx = toward.x - center.x
  const dy = toward.y - center.y
  const horizontal = Math.abs(dx) >= Math.abs(dy)
  const preferred = horizontal
    ? (dx >= 0 ? DIRECTION_RIGHT : DIRECTION_LEFT)
    : (dy >= 0 ? DIRECTION_DOWN : DIRECTION_UP)
  const opposite = oppositeDirection(preferred)
  const sides = [
    { side: DIRECTION_LEFT, point: { x: rect.x - PORT_GAP, y: center.y } },
    { side: DIRECTION_RIGHT, point: { x: rect.x + rect.width + PORT_GAP, y: center.y } },
    { side: DIRECTION_UP, point: { x: center.x, y: rect.y - PORT_GAP } },
    { side: DIRECTION_DOWN, point: { x: center.x, y: rect.y + rect.height + PORT_GAP } },
  ]
  return sides.map((item) => ({
    point: item.point,
    penalty: item.side === preferred ? 0 : item.side === opposite ? 20 : 8,
  }))
}

function oppositeDirection(direction: number): number {
  if (direction === DIRECTION_LEFT) return DIRECTION_RIGHT
  if (direction === DIRECTION_RIGHT) return DIRECTION_LEFT
  if (direction === DIRECTION_UP) return DIRECTION_DOWN
  return DIRECTION_UP
}

function buildAxisCoordinates(
  source: LayoutRect,
  target: LayoutRect,
  obstacles: LayoutRect[],
  axis: 'x' | 'y',
  bound: number,
  ports: number[],
): number[] {
  const values = [0, bound, ...ports]
  for (const rect of [source, target, ...obstacles]) {
    if (axis === 'x') {
      values.push(rect.x, rect.x + rect.width, rect.x + rect.width / 2)
    } else {
      values.push(rect.y, rect.y + rect.height, rect.y + rect.height / 2)
    }
  }
  const sorted = uniqueSorted(values.filter((value) => Number.isFinite(value) && value >= 0 && value <= bound))
  const channels: number[] = []
  for (let index = 1; index < sorted.length; index += 1) {
    const gap = sorted[index] - sorted[index - 1]
    if (gap > 12) channels.push((sorted[index] + sorted[index - 1]) / 2)
  }
  return uniqueSorted([...sorted, ...channels])
}

function segmentClear(x1: number, y1: number, x2: number, y2: number, obstacles: LayoutRect[]): boolean {
  for (const rect of obstacles) {
    if (Math.abs(y1 - y2) < EPSILON) {
      if (y1 > rect.y + EPSILON && y1 < rect.y + rect.height - EPSILON) {
        const min = Math.min(x1, x2)
        const max = Math.max(x1, x2)
        if (max > rect.x + EPSILON && min < rect.x + rect.width - EPSILON) return false
      }
    } else if (Math.abs(x1 - x2) < EPSILON) {
      if (x1 > rect.x + EPSILON && x1 < rect.x + rect.width - EPSILON) {
        const min = Math.min(y1, y2)
        const max = Math.max(y1, y2)
        if (max > rect.y + EPSILON && min < rect.y + rect.height - EPSILON) return false
      }
    }
  }
  return true
}

function pointInsideRect(x: number, y: number, rect: LayoutRect): boolean {
  return x > rect.x + EPSILON
    && x < rect.x + rect.width - EPSILON
    && y > rect.y + EPSILON
    && y < rect.y + rect.height - EPSILON
}

function inflateRect(rect: LayoutRect): LayoutRect {
  return {
    x: rect.x - OBSTACLE_GAP,
    y: rect.y - OBSTACLE_GAP,
    width: rect.width + OBSTACLE_GAP * 2,
    height: rect.height + OBSTACLE_GAP * 2,
  }
}

function rectCenter(rect: LayoutRect): LayoutPoint {
  return { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 }
}

function simplifyPoints(points: LayoutPoint[]): LayoutPoint[] {
  const deduped: LayoutPoint[] = []
  for (const point of points) {
    const previous = deduped[deduped.length - 1]
    if (!previous || Math.abs(previous.x - point.x) > EPSILON || Math.abs(previous.y - point.y) > EPSILON) {
      deduped.push(point)
    }
  }
  if (deduped.length <= 2) return deduped
  const result: LayoutPoint[] = [deduped[0]]
  for (let index = 1; index < deduped.length - 1; index += 1) {
    const previous = result[result.length - 1]
    const current = deduped[index]
    const next = deduped[index + 1]
    const collinearX = Math.abs(previous.x - current.x) < EPSILON && Math.abs(current.x - next.x) < EPSILON
    const collinearY = Math.abs(previous.y - current.y) < EPSILON && Math.abs(current.y - next.y) < EPSILON
    if (!collinearX && !collinearY) result.push(current)
  }
  result.push(deduped[deduped.length - 1])
  return result
}

function buildRoute(points: LayoutPoint[]): OrthogonalRoute {
  if (points.length < 2) {
    const point = points[0] || { x: 0, y: 0 }
    return { path: `M ${point.x} ${point.y}`, labelX: point.x, labelY: point.y, bends: [] }
  }
  const path = chamferedPath(points, 7)
  let longestIndex = 0
  let longestLength = -1
  for (let index = 1; index < points.length; index += 1) {
    const length = Math.abs(points[index].x - points[index - 1].x)
      + Math.abs(points[index].y - points[index - 1].y)
    if (length > longestLength) {
      longestLength = length
      longestIndex = index
    }
  }
  const start = points[longestIndex - 1]
  const end = points[longestIndex]
  const horizontal = Math.abs(start.y - end.y) < EPSILON
  return {
    path,
    labelX: (start.x + end.x) / 2 + (horizontal ? 0 : 10),
    labelY: (start.y + end.y) / 2 + (horizontal ? -9 : 0),
    bends: points.slice(1, -1),
  }
}

function chamferedPath(points: LayoutPoint[], radius: number): string {
  if (points.length === 2) return `M ${points[0].x} ${points[0].y} L ${points[1].x} ${points[1].y}`
  const segments = [`M ${points[0].x} ${points[0].y}`]
  for (let index = 1; index < points.length - 1; index += 1) {
    const previous = points[index - 1]
    const current = points[index]
    const next = points[index + 1]
    const inLength = Math.abs(current.x - previous.x) + Math.abs(current.y - previous.y)
    const outLength = Math.abs(next.x - current.x) + Math.abs(next.y - current.y)
    const cut = Math.min(radius, inLength / 2, outLength / 2)
    const before = pointToward(current, previous, cut)
    const after = pointToward(current, next, cut)
    segments.push(`L ${before.x} ${before.y}`, `L ${after.x} ${after.y}`)
  }
  const last = points[points.length - 1]
  segments.push(`L ${last.x} ${last.y}`)
  return segments.join(' ')
}

function pointToward(from: LayoutPoint, to: LayoutPoint, distance: number): LayoutPoint {
  const dx = to.x - from.x
  const dy = to.y - from.y
  const length = Math.abs(dx) + Math.abs(dy)
  if (length < EPSILON) return { ...from }
  return { x: from.x + (dx / length) * distance, y: from.y + (dy / length) * distance }
}

/** Fallback for callers that only need a deterministic 45-degree trace. */
export function octilinearRoute(from: LayoutPoint, to: LayoutPoint): OrthogonalRoute {
  const dx = to.x - from.x
  const dy = to.y - from.y
  const adx = Math.abs(dx)
  const ady = Math.abs(dy)
  const sx = dx >= 0 ? 1 : -1
  const sy = dy >= 0 ? 1 : -1
  if (adx < 8 || ady < 8) {
    return {
      path: `M ${from.x} ${from.y} L ${to.x} ${to.y}`,
      labelX: (from.x + to.x) / 2,
      labelY: (from.y + to.y) / 2 - 8,
      bends: [],
    }
  }
  if (adx >= ady) {
    const lead = (adx - ady) / 2
    const x1 = from.x + sx * lead
    const x2 = x1 + sx * ady
    return {
      path: `M ${from.x} ${from.y} L ${x1} ${from.y} L ${x2} ${to.y} L ${to.x} ${to.y}`,
      labelX: (x1 + x2) / 2,
      labelY: (from.y + to.y) / 2 - 9,
      bends: [{ x: x1, y: from.y }, { x: x2, y: to.y }],
    }
  }
  const lead = (ady - adx) / 2
  const y1 = from.y + sy * lead
  const y2 = y1 + sy * adx
  return {
    path: `M ${from.x} ${from.y} L ${from.x} ${y1} L ${to.x} ${y2} L ${to.x} ${to.y}`,
    labelX: (from.x + to.x) / 2 + 10,
    labelY: (y1 + y2) / 2,
    bends: [{ x: from.x, y: y1 }, { x: to.x, y: y2 }],
  }
}

function uniqueSorted(values: number[]): number[] {
  const result: number[] = []
  for (const value of [...values].sort((a, b) => a - b)) {
    if (!result.length || Math.abs(result[result.length - 1] - value) > EPSILON) result.push(value)
  }
  return result
}

function valueKey(value: number): string {
  return value.toFixed(2)
}

function stateId(pointIndex: number, direction: number): number {
  return pointIndex * STATE_DIRECTIONS + direction
}

class MinHeap {
  private values: HeapEntry[] = []

  get size(): number {
    return this.values.length
  }

  push(value: HeapEntry): void {
    this.values.push(value)
    this.bubbleUp(this.values.length - 1)
  }

  pop(): HeapEntry | undefined {
    if (!this.values.length) return undefined
    const first = this.values[0]
    const last = this.values.pop() as HeapEntry
    if (this.values.length) {
      this.values[0] = last
      this.bubbleDown(0)
    }
    return first
  }

  private bubbleUp(index: number): void {
    while (index > 0) {
      const parent = Math.floor((index - 1) / 2)
      if (this.values[parent].cost <= this.values[index].cost) break
      ;[this.values[parent], this.values[index]] = [this.values[index], this.values[parent]]
      index = parent
    }
  }

  private bubbleDown(index: number): void {
    while (true) {
      const left = index * 2 + 1
      const right = left + 1
      let smallest = index
      if (left < this.values.length && this.values[left].cost < this.values[smallest].cost) smallest = left
      if (right < this.values.length && this.values[right].cost < this.values[smallest].cost) smallest = right
      if (smallest === index) break
      ;[this.values[index], this.values[smallest]] = [this.values[smallest], this.values[index]]
      index = smallest
    }
  }
}
