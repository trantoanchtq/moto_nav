/** MotoNav look: warm ivory paper, slate ink, one clay accent (Claude palette), serif only for headings. */

import MaterialIcons from '@expo/vector-icons/MaterialIcons';
import { SourceSerif4_600SemiBold } from '@expo-google-fonts/source-serif-4/600SemiBold';
import React, { type ComponentProps, type ReactNode } from 'react';
import {
  ActivityIndicator,
  Pressable,
  StyleSheet,
  Text,
  TextInput,
  View,
  useColorScheme,
  type StyleProp,
  type TextInputProps,
  type TextProps,
  type ViewStyle,
} from 'react-native';

export type IconName = ComponentProps<typeof MaterialIcons>['name'];

export const FONTS = { SerifHeading: SourceSerif4_600SemiBold, ...MaterialIcons.font };

// Every text/background pair below is >= 4.5:1, control borders >= 3:1
const light = {
  paper: '#FAF9F5',
  card: '#FFFFFF',
  sunk: '#F0EEE6',
  line: '#E3E0D5',
  control: '#8F8D84',
  ink: '#141413',
  ink2: '#5E5D59',
  hint: '#73726C',
  accent: '#B4532F',
  onAccent: '#FFFFFF',
  accentText: '#A8482A',
  ok: '#4F6136',
  danger: '#A3302B',
  dangerBg: '#F8E9E4',
};

const dark: typeof light = {
  paper: '#1F1E1D',
  card: '#2B2A28',
  sunk: '#3A3936',
  line: '#3F3D39',
  control: '#7A7870',
  ink: '#FAF9F5',
  ink2: '#B0AEA5',
  hint: '#A3A197',
  accent: '#D97757',
  onAccent: '#141413',
  accentText: '#E8916F',
  ok: '#A9BF8A',
  danger: '#F0A097',
  dangerBg: '#42302B',
};

/** The active-ride panel stays slate in both modes so it is the first thing the eye finds. */
export const RIDE = { bg: '#262522', ink: '#FAF9F5', ink2: '#BDBAB0', accent: '#E8916F', line: '#45433E' };

export const useColors = () => (useColorScheme() === 'dark' ? dark : light);

export function Icon({ name, size = 24, color }: { name: IconName; size?: number; color?: string }) {
  const c = useColors();
  return <MaterialIcons name={name} size={size} color={color ?? c.ink} accessible={false} />;
}

const TYPE = StyleSheet.create({
  title: { fontFamily: 'SerifHeading', fontSize: 34, lineHeight: 42, letterSpacing: -0.4 },
  heading: { fontFamily: 'SerifHeading', fontSize: 21, lineHeight: 28 },
  body: { fontSize: 17, lineHeight: 23 },
  strong: { fontSize: 17, lineHeight: 23, fontWeight: '600' },
  small: { fontSize: 15, lineHeight: 20 },
});

export function Txt({
  kind = 'body',
  color,
  style,
  ...rest
}: TextProps & { kind?: keyof typeof TYPE; color?: string }) {
  const c = useColors();
  const isHeading = kind === 'title' || kind === 'heading';
  return (
    <Text
      accessibilityRole={isHeading ? 'header' : undefined}
      {...rest}
      style={[TYPE[kind], { color: color ?? (kind === 'small' ? c.ink2 : c.ink) }, style]}
    />
  );
}

export function Card({ children, style }: { children: ReactNode; style?: StyleProp<ViewStyle> }) {
  const c = useColors();
  return <View style={[s.card, { backgroundColor: c.card, borderColor: c.line }, style]}>{children}</View>;
}

export function Button({
  label,
  onPress,
  kind = 'quiet',
  icon,
  busy = false,
  disabled = false,
  style,
}: {
  label: string;
  onPress: () => void;
  kind?: 'primary' | 'quiet' | 'ride';
  icon?: IconName;
  busy?: boolean;
  disabled?: boolean;
  style?: StyleProp<ViewStyle>;
}) {
  const c = useColors();
  const bg = disabled ? c.sunk : kind === 'primary' ? c.accent : kind === 'ride' ? RIDE.bg : c.card;
  const fg = disabled ? c.ink2 : kind === 'primary' ? c.onAccent : kind === 'ride' ? RIDE.ink : c.ink;
  const border = disabled ? c.sunk : kind === 'primary' ? c.accent : kind === 'ride' ? RIDE.ink2 : c.control;
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityLabel={label}
      accessibilityState={{ disabled, busy }}
      disabled={disabled}
      onPress={onPress}
      style={({ pressed }) => [s.btn, { backgroundColor: bg, borderColor: border }, pressed && s.pressed, style]}
    >
      {busy ? <ActivityIndicator color={fg} /> : icon ? <Icon name={icon} size={22} color={fg} /> : null}
      <Text numberOfLines={1} adjustsFontSizeToFit style={[TYPE.strong, s.shrink, { color: fg }]}>
        {label}
      </Text>
    </Pressable>
  );
}

export function IconButton({
  icon,
  label,
  onPress,
  disabled = false,
  filled = false,
}: {
  icon: IconName;
  label: string;
  onPress: () => void;
  disabled?: boolean;
  filled?: boolean;
}) {
  const c = useColors();
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityLabel={label}
      accessibilityState={{ disabled }}
      disabled={disabled}
      onPress={onPress}
      style={({ pressed }) => [
        s.iconBtn,
        { backgroundColor: disabled ? c.sunk : filled ? c.accent : c.card, borderColor: disabled ? c.sunk : filled ? c.accent : c.control },
        pressed && s.pressed,
      ]}
    >
      <Icon name={icon} color={disabled ? c.ink2 : filled ? c.onAccent : c.ink} />
    </Pressable>
  );
}

export function Segmented<T extends string | number>({
  label,
  value,
  options,
  onChange,
}: {
  label: string;
  value: T;
  options: Array<{ value: T; label: string }>;
  onChange: (v: T) => void;
}) {
  const c = useColors();
  return (
    <View style={s.field}>
      <Txt kind="small">{label}</Txt>
      <View accessibilityRole="radiogroup" accessibilityLabel={label} style={[s.segments, { backgroundColor: c.sunk }]}>
        {options.map((o) => {
          const on = o.value === value;
          return (
            <Pressable
              key={String(o.value)}
              accessibilityRole="radio"
              accessibilityLabel={o.label}
              accessibilityState={{ checked: on }}
              onPress={() => onChange(o.value)}
              style={({ pressed }) => [
                s.segment,
                on && { backgroundColor: c.card, borderColor: c.control },
                pressed && s.pressed,
              ]}
            >
              <Text
                numberOfLines={1}
                adjustsFontSizeToFit
                style={[TYPE.small, { color: on ? c.ink : c.ink2, fontWeight: on ? '600' : '400' }]}
              >
                {o.label}
              </Text>
            </Pressable>
          );
        })}
      </View>
    </View>
  );
}

export function Field({ label, style, ...rest }: TextInputProps & { label: string; style?: StyleProp<ViewStyle> }) {
  const c = useColors();
  return (
    <View style={[s.field, style]}>
      <Txt kind="small">{label}</Txt>
      <TextInput
        accessibilityLabel={label}
        autoCapitalize="none"
        autoCorrect={false}
        placeholderTextColor={c.hint}
        {...rest}
        style={[s.input, { backgroundColor: c.card, borderColor: c.control, color: c.ink }]}
      />
    </View>
  );
}

export function Notice({ text, action, onAction, onClose }: {
  text: string;
  action?: string;
  onAction?: () => void;
  onClose: () => void;
}) {
  const c = useColors();
  return (
    <View accessibilityRole="alert" style={[s.notice, { backgroundColor: c.dangerBg }]}>
      <Icon name="error-outline" size={22} color={c.danger} />
      <View style={s.grow}>
        <Txt kind="small" color={c.ink}>{text}</Txt>
        {action && onAction ? (
          <Pressable accessibilityRole="button" onPress={onAction} hitSlop={8} style={s.noticeAction}>
            <Txt kind="small" color={c.danger} style={s.underline}>{action}</Txt>
          </Pressable>
        ) : null}
      </View>
      <Pressable accessibilityRole="button" accessibilityLabel="Đóng thông báo" onPress={onClose} hitSlop={14}>
        <Icon name="close" size={22} color={c.ink2} />
      </Pressable>
    </View>
  );
}

export const s = StyleSheet.create({
  grow: { flex: 1, minWidth: 0 },
  shrink: { flexShrink: 1 },
  row: { flexDirection: 'row', alignItems: 'center', gap: 12 },
  pressed: { opacity: 0.6 },
  underline: { textDecorationLine: 'underline', fontWeight: '600' },
  card: { borderRadius: 20, borderWidth: 1, padding: 16, gap: 16 },
  btn: {
    minHeight: 52,
    borderRadius: 14,
    borderWidth: 1,
    paddingHorizontal: 16,
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'center',
    gap: 8,
  },
  iconBtn: { width: 48, height: 48, borderRadius: 24, borderWidth: 1, alignItems: 'center', justifyContent: 'center' },
  field: { gap: 8 },
  segments: { flexDirection: 'row', borderRadius: 14, padding: 3 },
  segment: {
    flex: 1,
    minHeight: 44,
    borderRadius: 11,
    borderWidth: 1,
    borderColor: 'transparent',
    alignItems: 'center',
    justifyContent: 'center',
    paddingHorizontal: 8,
  },
  input: { minHeight: 50, borderRadius: 12, borderWidth: 1, paddingHorizontal: 14, fontSize: 17 },
  notice: { flexDirection: 'row', gap: 12, borderRadius: 16, padding: 14 },
  noticeAction: { alignSelf: 'flex-start', marginTop: 6 },
});
