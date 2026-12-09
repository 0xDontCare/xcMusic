package com.xcmusic.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.scrollBy
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowDownward
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.Checklist
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.DragHandle
import androidx.compose.material.icons.filled.GraphicEq
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.SelectAll
import androidx.compose.material.icons.filled.VerticalAlignTop
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.xcmusic.companion.data.QueueSnapshot
import com.xcmusic.companion.data.RadioJsonParsers
import com.xcmusic.companion.data.RadioTrack
import com.xcmusic.companion.data.ServerProfile
import kotlinx.coroutines.launch

private data class QueueRowItem(
    val uid: Long,
    val origIndex: Int,
    val track: RadioTrack
)

@OptIn(ExperimentalFoundationApi::class)
@Composable
fun QueueScreen(
    profile: ServerProfile?,
    queue: QueueSnapshot,
    loading: Boolean,
    onRefresh: () -> Unit,
    onJumpToIndex: (Int) -> Unit,
    onMoveItem: (Int, Int) -> Unit,
    onMoveIndices: (List<Int>, Int) -> Unit,
    onRemoveIndex: (Int) -> Unit,
    onRemoveIndices: (List<Int>) -> Unit,
    onClearQueue: () -> Unit,
    modifier: Modifier = Modifier
) {
    val authed = profile?.isAuthenticated == true
    val canControl = profile?.canControl == true
    val haptic = LocalHapticFeedback.current
    val scope = rememberCoroutineScope()
    val listState = rememberLazyListState()

    var localRows by remember { mutableStateOf<List<QueueRowItem>>(emptyList()) }
    var draggingUid by remember { mutableStateOf<Long?>(null) }
    var dragStartIndex by remember { mutableStateOf<Int?>(null) }
    var dragOffsetY by remember { mutableFloatStateOf(0f) }

    var selectionMode by remember { mutableStateOf(false) }
    var selectedIndices by remember { mutableStateOf<Set<Int>>(emptySet()) }

    // Synchronize local rows from host queue snapshot whenever not actively dragging
    LaunchedEffect(queue) {
        if (draggingUid == null) {
            localRows = queue.items.mapIndexed { idx, trk ->
                QueueRowItem(uid = (idx.toLong() shl 32) xor trk.trackId.hashCode().toLong(), origIndex = idx, track = trk)
            }
            // Prune out-of-range selected indices cleanly
            selectedIndices = selectedIndices.filter { it in queue.items.indices }.toSet()
            if (selectedIndices.isEmpty() && queue.items.isEmpty()) {
                selectionMode = false
            }
        }
    }

    val latestCanControl by rememberUpdatedState(canControl)
    val latestSelectionMode by rememberUpdatedState(selectionMode)
    val latestSelectedIndices by rememberUpdatedState(selectedIndices)

    fun moveSelectedBlockBy(delta: Int) {
        val n = queue.items.size
        val sel = selectedIndices.filter { it in 0 until n }.sorted()
        if (sel.isEmpty() || sel.size >= n) return
        val selSet = sel.toSet()
        val unselectedCount = n - sel.size
        val insertAt = if (delta < 0) {
            val firstSel = sel.first()
            val unselBefore = (0 until firstSel).count { it !in selSet }
            (unselBefore - 1).coerceAtLeast(0)
        } else {
            val lastSel = sel.last()
            val unselBefore = (0 until lastSel).count { it !in selSet }
            (unselBefore + 1).coerceAtMost(unselectedCount)
        }
        onMoveIndices(sel, insertAt)
        selectedIndices = (insertAt until (insertAt + sel.size)).toSet()
    }

    fun moveSelectedBlockAfterActive() {
        val n = queue.items.size
        val sel = selectedIndices.filter { it in 0 until n }.sorted()
        if (sel.isEmpty() || sel.size >= n) return
        val selSet = sel.toSet()
        val unselected = (0 until n).filter { it !in selSet }
        val activePos = queue.activeQueuePos
        val insertAt = if (activePos in 0 until n) {
            val unselIdxOfActive = unselected.indexOf(activePos)
            if (unselIdxOfActive >= 0) (unselIdxOfActive + 1).coerceAtMost(unselected.size)
            else unselected.count { it < activePos }
        } else {
            0
        }
        onMoveIndices(sel, insertAt)
        selectedIndices = (insertAt until (insertAt + sel.size)).toSet()
    }

    Column(
        modifier = modifier
            .fillMaxSize()
            .padding(horizontal = 12.dp, vertical = 8.dp)
    ) {
        if (selectionMode && canControl) {
            // Contextual Bulk Action Bar
            Surface(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(bottom = 8.dp),
                shape = RoundedCornerShape(12.dp),
                color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.55f),
                border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.6f))
            ) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 6.dp, vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    IconButton(
                        onClick = {
                            selectionMode = false
                            selectedIndices = emptySet()
                        },
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(Icons.Filled.Close, contentDescription = "Cancel selection")
                    }
                    Text(
                        text = "${selectedIndices.size} selected",
                        style = MaterialTheme.typography.titleSmall,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier.weight(1f)
                    )
                    IconButton(
                        onClick = {
                            selectedIndices = if (selectedIndices.size == queue.items.size) {
                                emptySet()
                            } else {
                                queue.items.indices.toSet()
                            }
                        },
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(Icons.Filled.SelectAll, contentDescription = "Select all", modifier = Modifier.size(20.dp))
                    }
                    IconButton(
                        onClick = { moveSelectedBlockBy(-1) },
                        enabled = selectedIndices.isNotEmpty() && selectedIndices.size < queue.items.size,
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(Icons.Filled.ArrowUpward, contentDescription = "Move selected up", modifier = Modifier.size(20.dp))
                    }
                    IconButton(
                        onClick = { moveSelectedBlockBy(1) },
                        enabled = selectedIndices.isNotEmpty() && selectedIndices.size < queue.items.size,
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(Icons.Filled.ArrowDownward, contentDescription = "Move selected down", modifier = Modifier.size(20.dp))
                    }
                    IconButton(
                        onClick = { moveSelectedBlockAfterActive() },
                        enabled = selectedIndices.isNotEmpty() && selectedIndices.size < queue.items.size,
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(
                            Icons.Filled.VerticalAlignTop,
                            contentDescription = "Move selected next",
                            modifier = Modifier.size(20.dp)
                        )
                    }
                    IconButton(
                        onClick = {
                            val toRemove = selectedIndices.sorted()
                            if (toRemove.isNotEmpty()) {
                                onRemoveIndices(toRemove)
                                selectedIndices = emptySet()
                                selectionMode = false
                            }
                        },
                        enabled = selectedIndices.isNotEmpty(),
                        modifier = Modifier.size(36.dp)
                    ) {
                        Icon(
                            Icons.Filled.Delete,
                            contentDescription = "Remove selected",
                            tint = if (selectedIndices.isNotEmpty()) MaterialTheme.colorScheme.error
                            else MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.size(20.dp)
                        )
                    }
                }
            }
        } else {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = "Host Active Queue (${queue.items.size})",
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold
                    )
                    if (canControl && queue.items.size > 1) {
                        Text(
                            text = "Drag handle to reorder • Long-press to multi-select",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
                Row {
                    if (canControl && queue.items.isNotEmpty()) {
                        IconButton(onClick = { selectionMode = true }) {
                            Icon(Icons.Filled.Checklist, contentDescription = "Multi-select queue")
                        }
                    }
                    IconButton(onClick = onRefresh, enabled = authed) {
                        Icon(Icons.Filled.Refresh, contentDescription = "Refresh queue")
                    }
                    if (canControl && queue.items.isNotEmpty()) {
                        IconButton(onClick = onClearQueue) {
                            Icon(
                                Icons.Filled.DeleteSweep,
                                contentDescription = "Clear queue",
                                tint = MaterialTheme.colorScheme.error
                            )
                        }
                    }
                }
            }
        }

        if (!authed) {
            Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text(
                    text = "Pair a user account to inspect and control the host's active queue.",
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
            return
        }

        if (loading && localRows.isEmpty()) {
            Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                CircularProgressIndicator()
            }
            return
        }

        if (localRows.isEmpty()) {
            Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text(
                    text = "The host queue is currently empty. Add tracks from the Library tab.",
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
            return
        }

        LazyColumn(
            state = listState,
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            itemsIndexed(localRows, key = { _, row -> row.uid }) { idx, row ->
                val isActive = row.origIndex == queue.activeQueuePos && draggingUid == null ||
                    (draggingUid != null && row.origIndex == queue.activeQueuePos)
                val isDragging = draggingUid == row.uid
                val isSelected = selectionMode && (row.origIndex in selectedIndices)

                Surface(
                    modifier = Modifier
                        .fillMaxWidth()
                        .zIndex(if (isDragging) 10f else 0f)
                        .graphicsLayer {
                            if (isDragging) {
                                translationY = dragOffsetY
                                scaleX = 1.02f
                                scaleY = 1.02f
                                shadowElevation = 12f
                            }
                        }
                        .combinedClickable(
                            enabled = canControl,
                            onClick = {
                                if (selectionMode) {
                                    selectedIndices = if (row.origIndex in selectedIndices) {
                                        selectedIndices - row.origIndex
                                    } else {
                                        selectedIndices + row.origIndex
                                    }
                                } else {
                                    onJumpToIndex(row.origIndex)
                                }
                            },
                            onLongClick = {
                                if (canControl) {
                                    haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                    selectionMode = true
                                    selectedIndices = selectedIndices + row.origIndex
                                }
                            }
                        ),
                    shape = RoundedCornerShape(10.dp),
                    color = when {
                        isDragging -> MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.85f)
                        isSelected -> MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.50f)
                        isActive -> MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.35f)
                        else -> MaterialTheme.colorScheme.surface
                    },
                    border = when {
                        isDragging -> BorderStroke(1.5.dp, MaterialTheme.colorScheme.primary)
                        isSelected -> BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.7f))
                        else -> null
                    }
                ) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(start = 10.dp, end = 4.dp, top = 8.dp, bottom = 8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        if (selectionMode && canControl) {
                            Checkbox(
                                checked = isSelected,
                                onCheckedChange = { checked ->
                                    selectedIndices = if (checked) {
                                        selectedIndices + row.origIndex
                                    } else {
                                        selectedIndices - row.origIndex
                                    }
                                },
                                modifier = Modifier.size(28.dp)
                            )
                            Spacer(Modifier.width(8.dp))
                        } else if (isActive) {
                            Icon(
                                Icons.Filled.GraphicEq,
                                contentDescription = "Playing",
                                tint = MaterialTheme.colorScheme.primary,
                                modifier = Modifier.size(20.dp)
                            )
                            Spacer(Modifier.width(8.dp))
                        } else {
                            Text(
                                text = "${idx + 1}",
                                style = MaterialTheme.typography.labelMedium,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                modifier = Modifier.width(24.dp)
                            )
                            Spacer(Modifier.width(8.dp))
                        }

                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = row.track.displayTitle,
                                style = MaterialTheme.typography.bodyMedium,
                                fontWeight = if (isActive) FontWeight.Bold else FontWeight.Medium,
                                color = if (isActive) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                            Text(
                                text = "${row.track.displayArtist} • ${RadioJsonParsers.formatDuration(row.track.durationSec)}",
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        }

                        if (canControl) {
                            if (!selectionMode) {
                                IconButton(
                                    onClick = { onRemoveIndex(row.origIndex) },
                                    modifier = Modifier.size(34.dp)
                                ) {
                                    Icon(
                                        Icons.Filled.Close,
                                        contentDescription = "Remove",
                                        tint = MaterialTheme.colorScheme.onSurfaceVariant,
                                        modifier = Modifier.size(16.dp)
                                    )
                                }
                            }
                            // Smooth vertical drag-to-reorder handle (drags single item or entire selected block!)
                            Box(
                                modifier = Modifier
                                    .size(width = 40.dp, height = 38.dp)
                                    .pointerInput(row.uid) {
                                        detectDragGestures(
                                            onDragStart = {
                                                if (!latestCanControl) return@detectDragGestures
                                                val start = localRows.indexOfFirst { it.uid == row.uid }
                                                if (start >= 0) {
                                                    haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                                    draggingUid = row.uid
                                                    dragStartIndex = start
                                                    dragOffsetY = 0f
                                                }
                                            },
                                            onDrag = { change, dragAmount ->
                                                if (draggingUid != row.uid) return@detectDragGestures
                                                change.consume()
                                                dragOffsetY += dragAmount.y

                                                val curIdx = localRows.indexOfFirst { it.uid == row.uid }
                                                if (curIdx < 0) return@detectDragGestures

                                                val visible = listState.layoutInfo.visibleItemsInfo
                                                val curInfo = visible.firstOrNull { it.key == row.uid }
                                                if (curInfo != null) {
                                                    val draggedMid = curInfo.offset + (curInfo.size / 2f) + dragOffsetY
                                                    val targetInfo = visible.firstOrNull { info ->
                                                        info.key != row.uid &&
                                                            info.index in localRows.indices &&
                                                            draggedMid >= info.offset &&
                                                            draggedMid <= info.offset + info.size
                                                    }
                                                    if (targetInfo != null && targetInfo.index != curIdx) {
                                                        val targetIdx = targetInfo.index
                                                        val updated = localRows.toMutableList()
                                                        val moved = updated.removeAt(curIdx)
                                                        updated.add(targetIdx, moved)
                                                        localRows = updated
                                                        dragOffsetY -= (targetInfo.offset - curInfo.offset)
                                                    }

                                                    // Gentle edge auto-scroll when dragging near top or bottom of list
                                                    val vpStart = listState.layoutInfo.viewportStartOffset
                                                    val vpEnd = listState.layoutInfo.viewportEndOffset
                                                    val edgeZone = 110f
                                                    if (draggedMid > vpEnd - edgeZone) {
                                                        scope.launch { listState.scrollBy(18f) }
                                                    } else if (draggedMid < vpStart + edgeZone) {
                                                        scope.launch { listState.scrollBy(-18f) }
                                                    }
                                                }
                                            },
                                            onDragEnd = {
                                                val start = dragStartIndex
                                                val end = localRows.indexOfFirst { it.uid == row.uid }
                                                val selNow = latestSelectedIndices
                                                val inSelMode = latestSelectionMode && selNow.size > 1 && (row.origIndex in selNow)
                                                draggingUid = null
                                                dragStartIndex = null
                                                dragOffsetY = 0f

                                                if (start != null && end >= 0 && start != end) {
                                                    if (inSelMode) {
                                                        val insertAt = localRows
                                                            .take(end)
                                                            .count { it.origIndex !in selNow }
                                                        onMoveIndices(selNow.sorted(), insertAt)
                                                        selectedIndices = (insertAt until (insertAt + selNow.size)).toSet()
                                                    } else {
                                                        onMoveItem(start, end)
                                                    }
                                                } else {
                                                    // Snap back cleanly if dropped on same slot
                                                    localRows = queue.items.mapIndexed { i, trk ->
                                                        QueueRowItem(
                                                            uid = (i.toLong() shl 32) xor trk.trackId.hashCode().toLong(),
                                                            origIndex = i,
                                                            track = trk
                                                        )
                                                    }
                                                }
                                            },
                                            onDragCancel = {
                                                draggingUid = null
                                                dragStartIndex = null
                                                dragOffsetY = 0f
                                                localRows = queue.items.mapIndexed { i, trk ->
                                                    QueueRowItem(
                                                        uid = (i.toLong() shl 32) xor trk.trackId.hashCode().toLong(),
                                                        origIndex = i,
                                                        track = trk
                                                    )
                                                }
                                            }
                                        )
                                    },
                                contentAlignment = Alignment.Center
                            ) {
                                Icon(
                                    Icons.Filled.DragHandle,
                                    contentDescription = "Drag to reorder",
                                    tint = if (isDragging) MaterialTheme.colorScheme.primary
                                    else MaterialTheme.colorScheme.onSurfaceVariant,
                                    modifier = Modifier.size(22.dp)
                                )
                            }
                        }
                    }
                }
            }
            item(key = "__bottom_spacer__") { Spacer(Modifier.height(12.dp)) }
        }
    }
}
