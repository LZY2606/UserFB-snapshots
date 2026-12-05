/**
 * Seed workspace used when data/messages does not exist yet. Each message has
 * exactly two language files on disk so a rename has to update both of them
 * (or neither).
 */
export const SEED_MESSAGES = Object.freeze([
  {
    id: 'release-notes',
    name: 'Release notice / 版本提示',
    en: "{n, plural, one{You have {n} new '{release}' note} other{You have {n} new '{release}' notes}}",
    zh: "{n, plural, other{你有 {n} 条新的 '{release}' 说明}}",
  },
  {
    id: 'party-invite',
    name: 'Party invitation / 聚会邀请',
    en:
      '{n, plural, one{{who} brings {n} guests} ' +
      'other{{who} brings {n} guests, including {host, plural, one{the host’s own} other{{host} and friends}}}}',
    zh:
      "{n, plural, other{{who} 带来 {n} 位客人，包括 {host, plural, other{{host} 和他的朋友}}}}",
  },
  {
    id: 'cart-totals',
    name: 'Cart totals / 购物车合计',
    en: '{n} {count}',
    zh: '{n} {count}',
  },
  {
    id: 'label-quotes',
    name: 'Quoted labels / 字面量示例',
    en: "It''s '{n}' on the label, but {n} items are listed",
    zh: "'{n}' 是字面量，实际有 {n} 件商品",
  },
]);
