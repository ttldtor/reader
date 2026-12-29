# Expanded native graphics

MATRIX_TOP

CASE MATH-11

~~~math
\sqrt{1+x^2}
~~~

CASE MATH-12

~~~math
\frac{1}{\sqrt{1+x^2}}+\sqrt{\frac{1}{2}}
~~~

CASE MATH-13

~~~math
\begin{pmatrix}1 & 2 \\ 3 & 4\end{pmatrix}
~~~

CASE MATH-14

~~~math
\begin{bmatrix}x_1^2 & \frac{1}{2} \\ \sqrt{x} & y\end{bmatrix}
~~~

CASE DIAGRAM-11

~~~mermaid
flowchart LR
A[Book] --> B[Text]
A --> C[Images]
~~~

CASE DIAGRAM-12

~~~mermaid
flowchart TB
A[Reader] --> B[Parse]
A --> C[Draw]
B --> D[Text]
B --> E[Images]
~~~

CASE SOURCE-11

~~~math
\begin{matrix}
1 & 2 \\
3
\end{matrix}
~~~

CASE SOURCE-12

~~~mermaid
flowchart LR
A --> B
B --> A
~~~

CASE SOURCE-13

~~~math
\unknown{x}
~~~

MATRIX_BOTTOM
