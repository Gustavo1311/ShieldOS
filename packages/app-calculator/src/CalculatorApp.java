package com.shield.app.ui.apps;

import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.math.BigDecimal;
import java.math.MathContext;

public final class CalculatorApp extends ShellApp {
    private String expr = "";
    private TextView display, preview;

    public CalculatorApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        Page p = page(T.t("Calculadora"));
        LinearLayout col = Ui.column(c);
        col.setPadding(Theme.dp(10), Theme.dp(8), Theme.dp(10), Theme.dp(10));
        display = Ui.text(c, "", 42, Theme.fg());
        display.setGravity(Gravity.END | Gravity.BOTTOM);
        display.setMaxLines(3);
        display.setContentDescription(null);
        col.addView(display, new LinearLayout.LayoutParams(-1, 0, 1.6f));
        preview = Ui.text(c, "", 20, Theme.dim());
        preview.setGravity(Gravity.END);
        col.addView(preview, Ui.wide(4));
        String[][] keys = {{"C", "(", ")", "÷"}, {"7", "8", "9", "×"}, {"4", "5", "6", "−"}, {"1", "2", "3", "+"}, {"0", ",", "⌫", "="}};
        for (String[] line : keys) {
            LinearLayout r = new LinearLayout(c);
            for (String k : line) {
                boolean op = "÷×−+C()⌫".contains(k);
                TextView b = Ui.button(c, k, k.equals("=") ? Ui.SUGGESTED : Ui.FLAT, v -> press(k));
                b.setTextSize(Theme.sp(22));
                b.setPadding(0, 0, 0, 0);  // in landscape the keys are short
                b.setMinHeight(0);
                b.setIncludeFontPadding(false);
                if (op) b.setTextColor(Theme.accentText());
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -1, 1);
                lp.setMargins(Theme.dp(4), Theme.dp(4), Theme.dp(4), Theme.dp(4));
                r.addView(b, lp);
            }
            col.addView(r, new LinearLayout.LayoutParams(-1, 0, 1));
        }
        push(p.body(col));
        show();
    }

    private void press(String k) {
        switch (k) {
            case "C": expr = ""; break;
            case "⌫": if (!expr.isEmpty()) expr = expr.substring(0, expr.length() - 1); break;
            case "=": {
                String r = eval(expr);
                if (r == null) shell.toast(T.t("Expressão inválida"));
                else expr = r;
                break;
            }
            default: if (expr.length() < 120) expr += k;
        }
        show();
    }

    private void show() {
        display.setText(expr.isEmpty() ? "0" : expr);
        String r = expr.matches(".*[÷×−+].*") ? eval(expr) : null;
        preview.setText(r == null ? "" : "= " + r);
        preview.setVisibility(View.VISIBLE);
    }

    // ---- evaluator: + - * / with precedence and parentheses ----
    private String in;
    private int at;

    private String eval(String s) {
        if (s.isEmpty()) return "";
        in = s;
        at = 0;
        try {
            BigDecimal v = sum();
            if (at != in.length()) return null;
            v = v.round(new MathContext(14)).stripTrailingZeros();
            String t = Math.abs(v.precision() - v.scale()) > 18 ? v.toString() : v.toPlainString();
            return t.replace('.', ',').replace('-', '−');
        } catch (RuntimeException e) {
            return null;
        }
    }

    private boolean eat(char ch) {
        if (at < in.length() && in.charAt(at) == ch) {
            at++;
            return true;
        }
        return false;
    }

    private BigDecimal sum() {
        BigDecimal v = product();
        for (;;) {
            if (eat('+')) v = v.add(product());
            else if (eat('−')) v = v.subtract(product());
            else return v;
        }
    }

    private BigDecimal product() {
        BigDecimal v = atom();
        for (;;) {
            if (eat('×')) v = v.multiply(atom(), MathContext.DECIMAL64);
            else if (eat('÷')) v = v.divide(atom(), MathContext.DECIMAL64);
            else return v;
        }
    }

    private BigDecimal atom() {
        if (eat('−')) return atom().negate();
        if (eat('(')) {
            BigDecimal v = sum();
            if (!eat(')')) throw new IllegalArgumentException();
            return v;
        }
        int s = at;
        while (at < in.length() && "0123456789,E".indexOf(in.charAt(at)) >= 0) at++;
        return new BigDecimal(in.substring(s, at).replace(',', '.'));
    }
}
