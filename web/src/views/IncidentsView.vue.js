import { computed, onMounted, ref } from 'vue';
import { useRouter } from 'vue-router';
import { ElMessage } from 'element-plus';
import { Search } from '@element-plus/icons-vue';
import { api, errorMessage } from '../api/client';
const router = useRouter();
const items = ref([]);
const loading = ref(true);
const status = ref('');
const severity = ref('');
const filtered = computed(() => items.value);
const openCount = computed(() => items.value.filter((item) => item.status !== 'CLOSED').length);
function severityLabel(value) {
    return { high: '高危', critical: '紧急', medium: '关注', low: '提示' }[value] || value;
}
function statusLabel(value) {
    return { OPEN: '待受理', ACKNOWLEDGED: '已确认', ASSIGNED: '已指派', PROCESSING: '处置中', RESOLVED: '已解决', FALSE_POSITIVE: '误报', CLOSED: '已关闭', REOPENED: '已重开' }[value] || value;
}
async function load() {
    loading.value = true;
    try {
        const data = await api('/api/incidents', { params: { status: status.value, severity: severity.value } });
        items.value = data.incidents;
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        loading.value = false;
    }
}
onMounted(load);
const __VLS_ctx = {
    ...{},
    ...{},
};
let __VLS_components;
let __VLS_intrinsics;
let __VLS_directives;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "page-stack" },
});
/** @type {__VLS_StyleScopedClasses['page-stack']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "page-intro" },
});
/** @type {__VLS_StyleScopedClasses['page-intro']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "eyebrow" },
});
/** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.h2, __VLS_intrinsics.h2)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "intro-stat" },
});
/** @type {__VLS_StyleScopedClasses['intro-stat']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.openCount);
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "toolbar-card" },
});
/** @type {__VLS_StyleScopedClasses['toolbar-card']} */ ;
let __VLS_0;
/** @ts-ignore @type {typeof __VLS_components.elSelect | typeof __VLS_components.ElSelect | typeof __VLS_components.elSelect | typeof __VLS_components.ElSelect} */
elSelect;
// @ts-ignore
const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({
    ...{ 'onChange': {} },
    modelValue: (__VLS_ctx.status),
    placeholder: "全部状态",
    clearable: true,
    ...{ style: {} },
}));
const __VLS_2 = __VLS_1({
    ...{ 'onChange': {} },
    modelValue: (__VLS_ctx.status),
    placeholder: "全部状态",
    clearable: true,
    ...{ style: {} },
}, ...__VLS_functionalComponentArgsRest(__VLS_1));
let __VLS_5;
const __VLS_6 = ({ change: {} },
    { onChange: (__VLS_ctx.load) });
const { default: __VLS_7 } = __VLS_3.slots;
let __VLS_8;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_9 = __VLS_asFunctionalComponent1(__VLS_8, new __VLS_8({
    label: "待受理",
    value: "OPEN",
}));
const __VLS_10 = __VLS_9({
    label: "待受理",
    value: "OPEN",
}, ...__VLS_functionalComponentArgsRest(__VLS_9));
let __VLS_13;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_14 = __VLS_asFunctionalComponent1(__VLS_13, new __VLS_13({
    label: "处置中",
    value: "PROCESSING",
}));
const __VLS_15 = __VLS_14({
    label: "处置中",
    value: "PROCESSING",
}, ...__VLS_functionalComponentArgsRest(__VLS_14));
let __VLS_18;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_19 = __VLS_asFunctionalComponent1(__VLS_18, new __VLS_18({
    label: "已关闭",
    value: "CLOSED",
}));
const __VLS_20 = __VLS_19({
    label: "已关闭",
    value: "CLOSED",
}, ...__VLS_functionalComponentArgsRest(__VLS_19));
// @ts-ignore
[openCount, status, load,];
var __VLS_3;
var __VLS_4;
let __VLS_23;
/** @ts-ignore @type {typeof __VLS_components.elSelect | typeof __VLS_components.ElSelect | typeof __VLS_components.elSelect | typeof __VLS_components.ElSelect} */
elSelect;
// @ts-ignore
const __VLS_24 = __VLS_asFunctionalComponent1(__VLS_23, new __VLS_23({
    ...{ 'onChange': {} },
    modelValue: (__VLS_ctx.severity),
    placeholder: "全部等级",
    clearable: true,
    ...{ style: {} },
}));
const __VLS_25 = __VLS_24({
    ...{ 'onChange': {} },
    modelValue: (__VLS_ctx.severity),
    placeholder: "全部等级",
    clearable: true,
    ...{ style: {} },
}, ...__VLS_functionalComponentArgsRest(__VLS_24));
let __VLS_28;
const __VLS_29 = ({ change: {} },
    { onChange: (__VLS_ctx.load) });
const { default: __VLS_30 } = __VLS_26.slots;
let __VLS_31;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_32 = __VLS_asFunctionalComponent1(__VLS_31, new __VLS_31({
    label: "高危",
    value: "high",
}));
const __VLS_33 = __VLS_32({
    label: "高危",
    value: "high",
}, ...__VLS_functionalComponentArgsRest(__VLS_32));
let __VLS_36;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_37 = __VLS_asFunctionalComponent1(__VLS_36, new __VLS_36({
    label: "紧急",
    value: "critical",
}));
const __VLS_38 = __VLS_37({
    label: "紧急",
    value: "critical",
}, ...__VLS_functionalComponentArgsRest(__VLS_37));
let __VLS_41;
/** @ts-ignore @type {typeof __VLS_components.elOption | typeof __VLS_components.ElOption} */
elOption;
// @ts-ignore
const __VLS_42 = __VLS_asFunctionalComponent1(__VLS_41, new __VLS_41({
    label: "关注",
    value: "medium",
}));
const __VLS_43 = __VLS_42({
    label: "关注",
    value: "medium",
}, ...__VLS_functionalComponentArgsRest(__VLS_42));
// @ts-ignore
[load, severity,];
var __VLS_26;
var __VLS_27;
let __VLS_46;
/** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
elButton;
// @ts-ignore
const __VLS_47 = __VLS_asFunctionalComponent1(__VLS_46, new __VLS_46({
    ...{ 'onClick': {} },
    icon: (__VLS_ctx.Search),
}));
const __VLS_48 = __VLS_47({
    ...{ 'onClick': {} },
    icon: (__VLS_ctx.Search),
}, ...__VLS_functionalComponentArgsRest(__VLS_47));
let __VLS_51;
const __VLS_52 = ({ click: {} },
    { onClick: (__VLS_ctx.load) });
const { default: __VLS_53 } = __VLS_49.slots;
// @ts-ignore
[load, Search,];
var __VLS_49;
var __VLS_50;
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "panel table-panel" },
});
__VLS_asFunctionalDirective(__VLS_directives.vLoading, {})(null, { ...__VLS_directiveBindingRestFields, value: (__VLS_ctx.loading) }, null, null);
/** @type {__VLS_StyleScopedClasses['panel']} */ ;
/** @type {__VLS_StyleScopedClasses['table-panel']} */ ;
let __VLS_54;
/** @ts-ignore @type {typeof __VLS_components.elTable | typeof __VLS_components.ElTable | typeof __VLS_components.elTable | typeof __VLS_components.ElTable} */
elTable;
// @ts-ignore
const __VLS_55 = __VLS_asFunctionalComponent1(__VLS_54, new __VLS_54({
    ...{ 'onRowClick': {} },
    data: (__VLS_ctx.filtered),
}));
const __VLS_56 = __VLS_55({
    ...{ 'onRowClick': {} },
    data: (__VLS_ctx.filtered),
}, ...__VLS_functionalComponentArgsRest(__VLS_55));
let __VLS_59;
const __VLS_60 = ({ rowClick: {} },
    { onRowClick: ((row) => __VLS_ctx.router.push(`/incidents/${row.id}`)) });
const { default: __VLS_61 } = __VLS_57.slots;
let __VLS_62;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_63 = __VLS_asFunctionalComponent1(__VLS_62, new __VLS_62({
    prop: "incidentNo",
    label: "编号",
    width: "190",
}));
const __VLS_64 = __VLS_63({
    prop: "incidentNo",
    label: "编号",
    width: "190",
}, ...__VLS_functionalComponentArgsRest(__VLS_63));
let __VLS_67;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_68 = __VLS_asFunctionalComponent1(__VLS_67, new __VLS_67({
    prop: "title",
    label: "险情",
    minWidth: "180",
}));
const __VLS_69 = __VLS_68({
    prop: "title",
    label: "险情",
    minWidth: "180",
}, ...__VLS_functionalComponentArgsRest(__VLS_68));
let __VLS_72;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_73 = __VLS_asFunctionalComponent1(__VLS_72, new __VLS_72({
    prop: "channelName",
    label: "频道",
    width: "140",
}));
const __VLS_74 = __VLS_73({
    prop: "channelName",
    label: "频道",
    width: "140",
}, ...__VLS_functionalComponentArgsRest(__VLS_73));
let __VLS_77;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn | typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_78 = __VLS_asFunctionalComponent1(__VLS_77, new __VLS_77({
    label: "等级",
    width: "100",
}));
const __VLS_79 = __VLS_78({
    label: "等级",
    width: "100",
}, ...__VLS_functionalComponentArgsRest(__VLS_78));
const { default: __VLS_82 } = __VLS_80.slots;
{
    const { default: __VLS_83 } = __VLS_80.slots;
    const [{ row }] = __VLS_vSlot(__VLS_83);
    let __VLS_84;
    /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
    elTag;
    // @ts-ignore
    const __VLS_85 = __VLS_asFunctionalComponent1(__VLS_84, new __VLS_84({
        effect: "dark",
        type: (['high', 'critical'].includes(row.severity) ? 'danger' : 'warning'),
    }));
    const __VLS_86 = __VLS_85({
        effect: "dark",
        type: (['high', 'critical'].includes(row.severity) ? 'danger' : 'warning'),
    }, ...__VLS_functionalComponentArgsRest(__VLS_85));
    const { default: __VLS_89 } = __VLS_87.slots;
    (__VLS_ctx.severityLabel(row.severity));
    // @ts-ignore
    [vLoading, loading, filtered, router, severityLabel,];
    var __VLS_87;
    // @ts-ignore
    [];
}
// @ts-ignore
[];
var __VLS_80;
let __VLS_90;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn | typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_91 = __VLS_asFunctionalComponent1(__VLS_90, new __VLS_90({
    label: "状态",
    width: "120",
}));
const __VLS_92 = __VLS_91({
    label: "状态",
    width: "120",
}, ...__VLS_functionalComponentArgsRest(__VLS_91));
const { default: __VLS_95 } = __VLS_93.slots;
{
    const { default: __VLS_96 } = __VLS_93.slots;
    const [{ row }] = __VLS_vSlot(__VLS_96);
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({
        ...{ class: "status-text" },
        ...{ class: (row.status) },
    });
    /** @type {__VLS_StyleScopedClasses['status-text']} */ ;
    (__VLS_ctx.statusLabel(row.status));
    // @ts-ignore
    [statusLabel,];
}
// @ts-ignore
[];
var __VLS_93;
let __VLS_97;
/** @ts-ignore @type {typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn | typeof __VLS_components.elTableColumn | typeof __VLS_components.ElTableColumn} */
elTableColumn;
// @ts-ignore
const __VLS_98 = __VLS_asFunctionalComponent1(__VLS_97, new __VLS_97({
    prop: "occurredAt",
    label: "发生时间",
    width: "210",
}));
const __VLS_99 = __VLS_98({
    prop: "occurredAt",
    label: "发生时间",
    width: "210",
}, ...__VLS_functionalComponentArgsRest(__VLS_98));
const { default: __VLS_102 } = __VLS_100.slots;
{
    const { default: __VLS_103 } = __VLS_100.slots;
    const [{ row }] = __VLS_vSlot(__VLS_103);
    (new Date(row.occurredAt).toLocaleString());
    // @ts-ignore
    [];
}
// @ts-ignore
[];
var __VLS_100;
// @ts-ignore
[];
var __VLS_57;
var __VLS_58;
if (!__VLS_ctx.filtered.length) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "empty-state" },
    });
    /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
}
// @ts-ignore
[filtered,];
const __VLS_export = (await import('vue')).defineComponent({});
export default {};
